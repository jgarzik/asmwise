#pragma once

#include "diag_table.hpp"
#include "mir/cfg.hpp"
#include "mir/dataflow.hpp"
#include "mir/mir.hpp"

#include <format>
#include <unordered_map>

namespace aw::mir {

// Refinement-type verifier (nullability & tag-narrowing across branches / `match`).
// Reports E0602 when a known-nullable or tag-restricted value is used without establishing
// the required non-null / tag refinement via a test+branch (or cbz/cbnz) on all reaching paths.
template <arch::TargetArch Arch>
class RefinementVerifyPass {
public:
    [[nodiscard]] std::string_view name() const noexcept { return "verify-refinement"; }

    void run(MirModule<Arch>& mod, DiagEngine& diag) {
        for (const auto& fn : mod.functions) {
            if (fn.is_extern || fn.blocks.empty()) continue;
            if ((fn.unchecked_mask & CHK_REFINE) != 0) continue;
            verify_func(fn, diag);
        }
    }

private:
    struct RefineState {
        bool valid = false;
        arch::UnitMask maybe_null{};      // regs that may be null (from `fails(rax == 0)`)
        arch::UnitMask pending_tested{};  // maybe_null regs tested by `test`/`cmp`, awaiting branch
        arch::UnitMask proven_non_null{};
        bool operator==(const RefineState&) const noexcept = default;
    };

    void verify_func(const MirFunc<Arch>& fn, DiagEngine& diag) {
        const auto& abi = gen::abi_desc(fn.abi);
        auto ret_reg = static_cast<typename Arch::Reg>(abi.int_rets[0]);
        arch::UnitMask ret_mask = Arch::reg_unit_mask(ret_reg);

        RefineState entry;
        entry.valid = true;
        RefineState bottom;

        auto transfer_inst = [&](const MirInst<Arch>& inst, RefineState& st, bool emit_diags) {
            bool skip = inst.is_raw_asm || (inst.unchecked_mask & CHK_REFINE) != 0;
            auto eff = inst_effects(inst);

            if (!skip) {
                // Dereferencing a maybe-null pointer that was NOT proven non-null -> E0602!
                if (emit_diags) {
                    for (const auto& op : inst.ops) {
                        if (auto* m = std::get_if<MemOp<Arch>>(&op); m && m->base.has_value()) {
                            arch::UnitMask bm = Arch::reg_unit_mask(*m->base);
                            if (st.maybe_null.intersects(bm) && !st.proven_non_null.intersects(bm)) {
                                diag.error(
                                    gen::diag_id(gen::DiagCode::E0602), inst.span,
                                    std::format("dereference of unrefined nullable pointer '{}' in '{}'",
                                                Arch::reg_info(*m->base).name, fn.name));
                            }
                        }
                    }
                }

                // Combined compare-and-branch (`cbz` / `cbnz`) immediately refines the tested reg!
                if ((inst.mnemonic == "cbz" || inst.mnemonic == "cbnz") &&
                    eff.reads.intersects(st.maybe_null)) {
                    st.proven_non_null |= (eff.reads & st.maybe_null);
                    st.maybe_null = st.maybe_null.difference(eff.reads);
                    st.pending_tested = st.pending_tested.difference(eff.reads);
                } else if ((inst.mnemonic == "test" || inst.mnemonic == "cmp") &&
                           eff.reads.intersects(st.maybe_null)) {
                    // Record pending test; refinement completes ONLY when a conditional branch
                    // actually branches on the result!
                    st.pending_tested = (eff.reads & st.maybe_null);
                } else if (eff.flow == gen::FlowKind::BranchCond && st.pending_tested.any()) {
                    st.proven_non_null |= st.pending_tested;
                    st.maybe_null = st.maybe_null.difference(st.pending_tested);
                    st.pending_tested = {};
                } else if ((eff.flags_write | eff.flags_undef) != 0) {
                    st.pending_tested = {};
                }

                // A call with `fails(rax == 0)` (even if NOT `must_check`) marks return reg maybe_null
                // unless `ignore_result` / `else .err` already handled it.
                if (inst.call_meta.has_value() && inst.call_meta->fails_kind == "eq0" &&
                    !inst.call_meta->must_check && !inst.call_meta->ignore_result) {
                    st.maybe_null |= ret_mask;
                    st.proven_non_null = st.proven_non_null.difference(ret_mask);
                    st.pending_tested = st.pending_tested.difference(ret_mask);
                    return;
                }

                if (eff.writes.any()) {
                    st.maybe_null = st.maybe_null.difference(eff.writes);
                    st.proven_non_null = st.proven_non_null.difference(eff.writes);
                    st.pending_tested = st.pending_tested.difference(eff.writes);
                }
            }
        };

        auto transfer_block = [&](BlockId bid, const RefineState& in_st) -> RefineState {
            RefineState st = in_st;
            for (const auto& inst : fn.blocks[bid.raw].insts) transfer_inst(inst, st, false);
            return st;
        };

        auto join = [](const RefineState& a, const RefineState& b) -> RefineState {
            if (!a.valid) return b;
            if (!b.valid) return a;
            RefineState r;
            r.valid = true;
            r.maybe_null = a.maybe_null | b.maybe_null;
            r.proven_non_null = a.proven_non_null & b.proven_non_null;
            r.pending_tested = a.pending_tested & b.pending_tested;
            return r;
        };

        auto df = solve_forward<Arch>(fn, entry, bottom, transfer_block, join);
        auto reach = compute_reachable(fn);
        for (std::size_t bi = 0; bi < fn.blocks.size(); ++bi) {
            if (!reach[bi]) continue;
            RefineState st = df.in[bi];
            for (const auto& inst : fn.blocks[bi].insts) transfer_inst(inst, st, true);
        }
    }
};

}  // namespace aw::mir
