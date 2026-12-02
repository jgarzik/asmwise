#pragma once

#include "abi_tables.hpp"
#include "diag_table.hpp"
#include "mir/cfg.hpp"
#include "mir/dataflow.hpp"
#include "mir/mir.hpp"

#include <format>
#include <optional>
#include <unordered_set>

namespace aw::mir {

template <arch::TargetArch Arch>
class StackVerifyPass {
public:
    [[nodiscard]] std::string_view name() const noexcept { return "verify-stack"; }

    void run(MirModule<Arch>& mod, DiagEngine& diag) {
        for (const auto& fn : mod.functions) {
            if (fn.is_extern || fn.blocks.empty()) continue;
            if ((fn.unchecked_mask & CHK_STACK) != 0) continue;
            verify_func(fn, diag);
        }
    }

private:
    struct StackState {
        bool valid = false;
        bool conflict = false;
        bool dynamic = false;
        int32_t depth = 0;  // net SP delta from function entry (negative = pushed/allocated)
        arch::UnitMask saved_callee{};          // callee-saved regs currently saved on stack
        arch::UnitMask modified_saved_callee{}; // callee-saved regs modified while saved (must be popped)
        arch::UnitMask clobbered_callee{};      // callee-saved regs modified while NOT saved

        bool operator==(const StackState&) const noexcept = default;
    };

    static arch::UnitMask callee_saved_mask(gen::AbiKind abi) {
        arch::UnitMask m;
        const auto& desc = gen::abi_desc(abi);
        for (uint8_t i = 0; i < desc.callee_saved_count; ++i) {
            auto r = static_cast<typename Arch::Reg>(desc.callee_saved[i]);
            // SP/FP handled explicitly via frame/stack analysis
            if (r == Arch::kStackPtr) continue;
            m |= Arch::reg_unit_mask(r);
        }
        return m;
    }

    void verify_func(const MirFunc<Arch>& fn, DiagEngine& diag) {
        const auto& abi = gen::abi_desc(fn.abi);
        arch::UnitMask cs_mask = callee_saved_mask(fn.abi);

        StackState entry;
        entry.valid = true;
        entry.depth = 0;

        StackState bottom;
        bool reported_merge = false;

        auto transfer_inst = [&](const MirInst<Arch>& inst, StackState& st, bool emit_diags) {
            if (inst.is_raw_asm || (inst.unchecked_mask & CHK_STACK) != 0) return;
            auto eff = inst_effects(inst);

            // Track push/pop / stp/ldp save & restore of callee-saved regs
            if constexpr (std::is_same_v<Arch, arch::X86_64>) {
                if (inst.mnemonic == "push" && inst.ops.size() == 1) {
                    if (auto* pr = std::get_if<PhysRegOp<Arch>>(&inst.ops[0])) {
                        st.saved_callee |= Arch::reg_unit_mask(pr->reg);
                    }
                } else if (inst.mnemonic == "pop" && inst.ops.size() == 1) {
                    if (auto* pr = std::get_if<PhysRegOp<Arch>>(&inst.ops[0])) {
                        arch::UnitMask um = Arch::reg_unit_mask(pr->reg);
                        st.saved_callee = st.saved_callee.difference(um);
                        st.modified_saved_callee = st.modified_saved_callee.difference(um);
                        st.clobbered_callee = st.clobbered_callee.difference(um);
                    }
                } else if (inst.mnemonic == "leave") {
                    st.depth = 0;
                    st.dynamic = false;
                    arch::UnitMask rbp_m = Arch::reg_unit_mask(gen::x86_64::Reg::RBP);
                    st.saved_callee = st.saved_callee.difference(rbp_m);
                    st.modified_saved_callee = st.modified_saved_callee.difference(rbp_m);
                    st.clobbered_callee = st.clobbered_callee.difference(rbp_m);
                }
            } else {
                auto is_stack_mem = [](const MirOperand<Arch>& op) -> bool {
                    if (auto* m = std::get_if<MemOp<Arch>>(&op)) {
                        return m->base.has_value() &&
                               (*m->base == gen::aarch64::Reg::SP ||
                                *m->base == gen::aarch64::Reg::X29);
                    }
                    return false;
                };
                if (inst.mnemonic == "stp" && inst.ops.size() == 3 && is_stack_mem(inst.ops[2])) {
                    if (auto* p0 = std::get_if<PhysRegOp<Arch>>(&inst.ops[0])) {
                        st.saved_callee |= Arch::reg_unit_mask(p0->reg);
                    }
                    if (auto* p1 = std::get_if<PhysRegOp<Arch>>(&inst.ops[1])) {
                        st.saved_callee |= Arch::reg_unit_mask(p1->reg);
                    }
                } else if (inst.mnemonic == "ldp" && inst.ops.size() == 3 && is_stack_mem(inst.ops[2])) {
                    if (auto* p0 = std::get_if<PhysRegOp<Arch>>(&inst.ops[0])) {
                        arch::UnitMask m0 = Arch::reg_unit_mask(p0->reg);
                        st.saved_callee = st.saved_callee.difference(m0);
                        st.modified_saved_callee = st.modified_saved_callee.difference(m0);
                        st.clobbered_callee = st.clobbered_callee.difference(m0);
                    }
                    if (auto* p1 = std::get_if<PhysRegOp<Arch>>(&inst.ops[1])) {
                        arch::UnitMask m1 = Arch::reg_unit_mask(p1->reg);
                        st.saved_callee = st.saved_callee.difference(m1);
                        st.modified_saved_callee = st.modified_saved_callee.difference(m1);
                        st.clobbered_callee = st.clobbered_callee.difference(m1);
                    }
                }
            }

            // Record callee-saved modification: track both unsaved writes and writes to saved
            // registers (which must still be restored via pop/ldp/leave before return!).
            if (inst.mnemonic != "pop" && inst.mnemonic != "ldp" && inst.mnemonic != "leave") {
                arch::UnitMask written_cs = eff.writes & cs_mask;
                arch::UnitMask unsaved = written_cs.difference(st.saved_callee);
                arch::UnitMask mod_saved = written_cs & st.saved_callee;
                if (unsaved.any()) st.clobbered_callee |= unsaved;
                if (mod_saved.any()) st.modified_saved_callee |= mod_saved;
            }

            // Check call-site stack alignment (`E0402`) BEFORE applying delta
            if (emit_diags && eff.flow == gen::FlowKind::Call && !st.dynamic && !st.conflict) {
                int32_t total_off = static_cast<int32_t>(abi.entry_stack_misalign) - st.depth;
                int32_t align = static_cast<int32_t>(abi.stack_align);
                if (align > 0 && (total_off % align) != 0) {
                    diag.error(
                        gen::diag_id(gen::DiagCode::E0402), inst.span,
                        std::format("stack pointer misaligned at call site in '{}' "
                                    "(offset {} is not {}-byte aligned)",
                                    fn.name, total_off, align));
                }
            }

            // Apply stack delta
            if (eff.stack_dynamic && inst.mnemonic != "leave") {
                st.dynamic = true;
            } else if (inst.mnemonic != "leave") {
                st.depth += eff.stack_delta;
            }

            // Check return invariants (`E0404` & `E0403`)
            if (emit_diags && eff.flow == gen::FlowKind::Ret) {
                if (!st.dynamic && !st.conflict && st.depth != 0) {
                    diag.error(
                        gen::diag_id(gen::DiagCode::E0404), inst.span,
                        std::format("non-zero stack depth ({} bytes) on return from '{}'",
                                    st.depth, fn.name));
                }
                if (!fn.is_handler &&
                    (st.clobbered_callee.any() || st.modified_saved_callee.any())) {
                    diag.error(
                        gen::diag_id(gen::DiagCode::E0403), inst.span,
                        std::format("callee-saved register modified without restoration before return in '{}'",
                                    fn.name));
                }
            }
        };

        auto transfer_block = [&](BlockId bid, const StackState& in_st) -> StackState {
            StackState st = in_st;
            for (const auto& inst : fn.blocks[bid.raw].insts) {
                transfer_inst(inst, st, false);
            }
            return st;
        };

        auto join = [&](const StackState& a, const StackState& b) -> StackState {
            if (!a.valid) return b;
            if (!b.valid) return a;
            StackState r = a;
            r.dynamic = a.dynamic || b.dynamic;
            r.clobbered_callee = a.clobbered_callee | b.clobbered_callee;
            r.modified_saved_callee = a.modified_saved_callee | b.modified_saved_callee;
            r.saved_callee = a.saved_callee & b.saved_callee;
            if (!r.dynamic && a.depth != b.depth) {
                r.conflict = true;
            }
            r.conflict = r.conflict || b.conflict;
            return r;
        };

        auto df = solve_forward<Arch>(fn, entry, bottom, transfer_block, join);
        auto reach = compute_reachable(fn);

        // Emit diagnostics on converged states
        for (std::size_t bi = 0; bi < fn.blocks.size(); ++bi) {
            if (!reach[bi]) continue;
            const auto& blk = fn.blocks[bi];
            if (df.in[bi].conflict && !reported_merge) {
                SourceSpan sp = blk.insts.empty() ? fn.span : blk.insts[0].span;
                diag.error(
                    gen::diag_id(gen::DiagCode::E0401), sp,
                    std::format("inconsistent stack depth at merge block '{}' in '{}'",
                                blk.label, fn.name));
                reported_merge = true;
            }
            StackState st = df.in[bi];
            for (const auto& inst : blk.insts) {
                transfer_inst(inst, st, true);
            }
        }
    }
};

}  // namespace aw::mir
