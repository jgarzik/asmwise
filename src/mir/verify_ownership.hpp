#pragma once

#include "abi_tables.hpp"
#include "diag_table.hpp"
#include "mir/cfg.hpp"
#include "mir/dataflow.hpp"
#include "mir/mir.hpp"

#include <format>

namespace aw::mir {

// Linear resource ownership verifier (`owned<T>` / `consume<T>`).
// Detects leaked owned resources on exit (E0600) and use-after-consume/move (E0601).
template <arch::TargetArch Arch>
class OwnershipVerifyPass {
public:
    [[nodiscard]] std::string_view name() const noexcept { return "verify-ownership"; }

    void run(MirModule<Arch>& mod, DiagEngine& diag) {
        for (const auto& fn : mod.functions) {
            if (fn.is_extern || fn.blocks.empty()) continue;
            if ((fn.unchecked_mask & CHK_OWNERSHIP) != 0) continue;
            verify_func(fn, diag);
        }
    }

private:
    struct OwnState {
        bool valid = false;
        arch::UnitMask owned{};     // physical register units currently holding an owned resource
        arch::UnitMask consumed{};  // recently consumed/moved units (for E0601 use-after-consume)
        SourceSpan def_span{};
        SourceSpan consume_span{};

        bool operator==(const OwnState& o) const noexcept {
            return valid == o.valid && owned == o.owned && consumed == o.consumed;
        }
    };

    void verify_func(const MirFunc<Arch>& fn, DiagEngine& diag) {
        const auto& abi = gen::abi_desc(fn.abi);
        auto ret_reg = static_cast<typename Arch::Reg>(abi.int_rets[0]);
        auto arg0_reg = static_cast<typename Arch::Reg>(abi.int_args[0]);
        arch::UnitMask ret_mask = Arch::reg_unit_mask(ret_reg);
        arch::UnitMask arg0_mask = Arch::reg_unit_mask(arg0_reg);

        OwnState entry;
        entry.valid = true;
        OwnState bottom;

        auto transfer_inst = [&](const MirInst<Arch>& inst, OwnState& st, bool emit_diags) {
            bool skip = inst.is_raw_asm || (inst.unchecked_mask & CHK_OWNERSHIP) != 0;
            auto eff = inst_effects(inst);

            if (!skip) {
                // 1. Check use-after-consume (`E0601`)
                if (emit_diags && (eff.reads & st.consumed).any()) {
                    Diagnostic d;
                    d.code = std::string(gen::diag_id(gen::DiagCode::E0601));
                    d.severity = DiagSeverity::Error;
                    d.message = std::format("use of owned resource after move or consumption in '{}'",
                                            fn.name);
                    if (inst.span.is_valid()) {
                        d.labels.push_back(DiagLabel{inst.span, "used after consumption here", true});
                    }
                    if (st.consume_span.is_valid()) {
                        d.labels.push_back(DiagLabel{st.consume_span, "resource consumed here", false});
                    }
                    diag.emit(std::move(d));
                }

                // 2. Ownership transfer on reg-to-reg `mov dst, src`
                if (inst.mnemonic == "mov" && inst.ops.size() == 2 &&
                    std::holds_alternative<PhysRegOp<Arch>>(inst.ops[0]) &&
                    std::holds_alternative<PhysRegOp<Arch>>(inst.ops[1])) {
                    auto dreg = std::get<PhysRegOp<Arch>>(inst.ops[0]).reg;
                    auto sreg = std::get<PhysRegOp<Arch>>(inst.ops[1]).reg;
                    arch::UnitMask sm = Arch::reg_unit_mask(sreg);
                    arch::UnitMask dm = Arch::reg_write_mask(dreg);
                    if (st.owned.intersects(sm)) {
                        st.owned = st.owned.difference(sm);
                        st.owned |= dm;
                        st.consumed |= sm.difference(dm);
                        st.consumed = st.consumed.difference(dm);
                        st.consume_span = inst.span;
                        return;
                    }
                }

                // 3. Call consuming arg0 (`consume<T>`)
                if (inst.marks_owned_consume) {
                    if (st.owned.intersects(arg0_mask)) {
                        st.owned = st.owned.difference(arg0_mask);
                        st.consumed |= arg0_mask;
                        st.consume_span = inst.span;
                    }
                }

                // 4. Call returning `owned<T>`: if ret_reg ALREADY holds an unconsumed owned
                // resource (e.g., back-to-back calls returning owned<T>), report leak E0600!
                if (inst.marks_owned_def) {
                    if (emit_diags && st.owned.intersects(ret_mask)) {
                        diag.error(gen::diag_id(gen::DiagCode::E0600), inst.span,
                                   std::format("owned resource overwritten without being consumed in '{}'",
                                               fn.name));
                    }
                    st.owned |= ret_mask;
                    st.consumed = st.consumed.difference(ret_mask);
                    st.def_span = inst.span;
                    return;
                }

                // 5. Return: transfer ownership if function returns `owned<T>`, else error on leak!
                if (eff.flow == gen::FlowKind::Ret) {
                    arch::UnitMask leaked = st.owned;
                    if (fn.returns_owned) {
                        leaked = leaked.difference(ret_mask);
                    }
                    if (emit_diags && leaked.any()) {
                        Diagnostic d;
                        d.code = std::string(gen::diag_id(gen::DiagCode::E0600));
                        d.severity = DiagSeverity::Error;
                        d.message = std::format("owned resource leaked on return from '{}'", fn.name);
                        if (inst.span.is_valid()) {
                            d.labels.push_back(DiagLabel{inst.span, "owned resource still live here", true});
                        }
                        if (st.def_span.is_valid()) {
                            d.labels.push_back(DiagLabel{st.def_span, "owned resource acquired here", false});
                        }
                        diag.emit(std::move(d));
                    }
                    return;
                }

                // 6. Overwriting an owned register without consuming it leaks it!
                arch::UnitMask overwritten = (eff.writes | eff.clobbers) & st.owned;
                if (overwritten.any()) {
                    // Zeroing ret_reg on error path (`xor r, r` with identical regs, `mov r, 0`,
                    // or AArch64 `mov x0, xzr`/`mov w0, wzr`) clears null-owned.
                    bool is_self_xor =
                        inst.mnemonic == "xor" && inst.ops.size() == 2 &&
                        std::holds_alternative<PhysRegOp<Arch>>(inst.ops[0]) &&
                        std::holds_alternative<PhysRegOp<Arch>>(inst.ops[1]) &&
                        std::get<PhysRegOp<Arch>>(inst.ops[0]).reg ==
                            std::get<PhysRegOp<Arch>>(inst.ops[1]).reg;
                    bool is_mov_zero_imm =
                        inst.mnemonic == "mov" && inst.ops.size() == 2 &&
                        std::holds_alternative<ImmOp>(inst.ops[1]) &&
                        std::get<ImmOp>(inst.ops[1]).symbol.empty() &&
                        std::get<ImmOp>(inst.ops[1]).value == 0;
                    bool is_arm_mov_zr = false;
                    if constexpr (std::is_same_v<Arch, arch::AArch64>) {
                        if (inst.mnemonic == "mov" && inst.ops.size() == 2) {
                            if (auto* sr = std::get_if<PhysRegOp<Arch>>(&inst.ops[1])) {
                                is_arm_mov_zr = (sr->reg == gen::aarch64::Reg::XZR ||
                                                 sr->reg == gen::aarch64::Reg::WZR);
                            }
                        }
                    }
                    bool is_zero_ret = (is_self_xor || is_mov_zero_imm || is_arm_mov_zr) &&
                                       overwritten.contains_all(ret_mask);
                    if (emit_diags && !is_zero_ret) {
                        diag.error(gen::diag_id(gen::DiagCode::E0600), inst.span,
                                   std::format("owned resource overwritten without being consumed in '{}'",
                                               fn.name));
                    }
                    st.owned = st.owned.difference(overwritten);
                }

                // Any fresh write clears Consumed status on written reg
                if (eff.writes.any()) {
                    st.consumed = st.consumed.difference(eff.writes);
                }
            }
        };

        auto transfer_block = [&](BlockId bid, const OwnState& in_st) -> OwnState {
            OwnState st = in_st;
            for (const auto& inst : fn.blocks[bid.raw].insts) transfer_inst(inst, st, false);
            return st;
        };

        auto join = [](const OwnState& a, const OwnState& b) -> OwnState {
            if (!a.valid) return b;
            if (!b.valid) return a;
            OwnState r;
            r.valid = true;
            r.owned = a.owned | b.owned;
            r.consumed = a.consumed | b.consumed;
            r.def_span = a.owned.any() ? a.def_span : b.def_span;
            r.consume_span = a.consumed.any() ? a.consume_span : b.consume_span;
            return r;
        };

        auto df = solve_forward<Arch>(fn, entry, bottom, transfer_block, join);
        auto reach = compute_reachable(fn);
        for (std::size_t bi = 0; bi < fn.blocks.size(); ++bi) {
            if (!reach[bi]) continue;
            OwnState st = df.in[bi];
            for (const auto& inst : fn.blocks[bi].insts) transfer_inst(inst, st, true);
        }
    }
};

}  // namespace aw::mir
