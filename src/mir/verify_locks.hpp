#pragma once

#include "diag_table.hpp"
#include "mir/cfg.hpp"
#include "mir/dataflow.hpp"
#include "mir/mir.hpp"

#include <algorithm>
#include <format>
#include <set>
#include <string>

namespace aw::mir {

// Concurrency, atomicity, and lock-set verifier:
// - E0603: non-atomic access to an `atomic<T>` struct field
// - E0604: access to a `guarded(mutex)` field or `requires_lock(mutex)` call without holding `mutex`
// - E0605: double-lock, double-unlock, single-branch lock leak, or missing `acquires(mutex)` on exit
template <arch::TargetArch Arch>
class LockVerifyPass {
public:
    [[nodiscard]] std::string_view name() const noexcept { return "verify-locks"; }

    void run(MirModule<Arch>& mod, DiagEngine& diag) {
        for (const auto& fn : mod.functions) {
            if (fn.is_extern || fn.blocks.empty()) continue;
            if ((fn.unchecked_mask & CHK_LOCKS) != 0) continue;
            verify_func(fn, diag);
        }
    }

private:
    struct LockState {
        bool valid = false;
        std::set<std::string> must_held;  // intersection on merge: guaranteed held on ALL paths
        std::set<std::string> may_held;   // union on merge: possibly held on SOME path
        bool operator==(const LockState&) const noexcept = default;
    };

    void verify_func(const MirFunc<Arch>& fn, DiagEngine& diag) {
        LockState entry;
        entry.valid = true;
        if (!fn.requires_lock.empty()) {
            entry.must_held.insert(fn.requires_lock);
            entry.may_held.insert(fn.requires_lock);
        }
        if (!fn.releases_lock.empty()) {
            entry.must_held.insert(fn.releases_lock);
            entry.may_held.insert(fn.releases_lock);
        }
        LockState bottom;

        auto transfer_inst = [&](const MirInst<Arch>& inst, LockState& st, bool emit_diags) {
            if (inst.is_raw_asm || (inst.unchecked_mask & CHK_LOCKS) != 0) return;
            auto eff = inst_effects(inst);

            // 1. Check memory operand atomic & guarded(mutex) contracts!
            if (emit_diags && inst.mnemonic != "lea") {
                for (const auto& op : inst.ops) {
                    if (auto* m = std::get_if<MemOp<Arch>>(&op)) {
                        if (m->field_is_atomic &&
                            eff.mem_order == gen::MemOrder::None && !inst.is_pseudo_atomic) {
                            diag.error(
                                gen::diag_id(gen::DiagCode::E0603), inst.span,
                                std::format("non-atomic instruction '{}' accesses atomic<T> field in '{}'",
                                            inst.mnemonic, fn.name),
                                "atomic field requires atomic.* pseudo-op or locked/acquire-release instruction");
                        }
                        if (!m->field_guard.empty() && !st.must_held.contains(m->field_guard)) {
                            diag.error(
                                gen::diag_id(gen::DiagCode::E0604), inst.span,
                                std::format("access to field guarded by '{}' without holding lock in '{}'",
                                            m->field_guard, fn.name));
                        }
                    }
                }
            }

            // 2. Check call lock annotations (`requires_lock`, `acquires`, `releases`)
            if (inst.call_meta.has_value()) {
                const auto& cm = *inst.call_meta;
                if (!cm.requires_lock.empty() && !st.must_held.contains(cm.requires_lock)) {
                    if (emit_diags) {
                        diag.error(
                            gen::diag_id(gen::DiagCode::E0604), inst.span,
                            std::format("call to '{}' requires holding lock '{}' in '{}'",
                                        cm.callee, cm.requires_lock, fn.name));
                    }
                }
                if (!cm.acquires_lock.empty()) {
                    if (st.may_held.contains(cm.acquires_lock)) {
                        if (emit_diags) {
                            diag.error(
                                gen::diag_id(gen::DiagCode::E0605), inst.span,
                                std::format("double-lock of '{}' via '{}' in '{}'",
                                            cm.acquires_lock, cm.callee, fn.name));
                        }
                    }
                    st.must_held.insert(cm.acquires_lock);
                    st.may_held.insert(cm.acquires_lock);
                }
                if (!cm.releases_lock.empty()) {
                    if (!st.must_held.contains(cm.releases_lock)) {
                        if (emit_diags) {
                            diag.error(
                                gen::diag_id(gen::DiagCode::E0605), inst.span,
                                std::format("unlock of unheld lock '{}' via '{}' in '{}'",
                                            cm.releases_lock, cm.callee, fn.name));
                        }
                    }
                    st.must_held.erase(cm.releases_lock);
                    st.may_held.erase(cm.releases_lock);
                }
            }

            // 3. Check lock obligations on function exit
            if (emit_diags && eff.flow == gen::FlowKind::Ret) {
                // Any lock possibly held on SOME path that is not allowed to escape -> E0605!
                for (const auto& lk : st.may_held) {
                    bool allowed = (lk == fn.acquires_lock) || (lk == fn.requires_lock);
                    if (!allowed) {
                        diag.error(
                            gen::diag_id(gen::DiagCode::E0605), inst.span,
                            std::format("lock '{}' held on return from '{}' without being released",
                                        lk, fn.name));
                    }
                }
                // A function annotated `acquires(mu)` MUST hold `mu` on all return paths!
                if (!fn.acquires_lock.empty() && !st.must_held.contains(fn.acquires_lock)) {
                    diag.error(
                        gen::diag_id(gen::DiagCode::E0605), inst.span,
                        std::format("function '{}' declared acquires('{}') returns without holding lock",
                                    fn.name, fn.acquires_lock));
                }
            }
        };

        auto transfer_block = [&](BlockId bid, const LockState& in_st) -> LockState {
            LockState st = in_st;
            for (const auto& inst : fn.blocks[bid.raw].insts) transfer_inst(inst, st, false);
            return st;
        };

        // Must-hold intersection + May-hold union on CFG merge
        auto join = [](const LockState& a, const LockState& b) -> LockState {
            if (!a.valid) return b;
            if (!b.valid) return a;
            LockState r;
            r.valid = true;
            for (const auto& lk : a.must_held) {
                if (b.must_held.contains(lk)) r.must_held.insert(lk);
            }
            r.may_held = a.may_held;
            r.may_held.insert(b.may_held.begin(), b.may_held.end());
            return r;
        };

        auto df = solve_forward<Arch>(fn, entry, bottom, transfer_block, join);
        auto reach = compute_reachable(fn);
        for (std::size_t bi = 0; bi < fn.blocks.size(); ++bi) {
            if (!reach[bi]) continue;
            LockState st = df.in[bi];
            for (const auto& inst : fn.blocks[bi].insts) transfer_inst(inst, st, true);
        }
    }
};

}  // namespace aw::mir
