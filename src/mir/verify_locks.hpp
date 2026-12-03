#pragma once

#include "core/bits.hpp"
#include "diag_table.hpp"
#include "mir/cfg.hpp"
#include "mir/dataflow.hpp"
#include "mir/mir.hpp"

#include <format>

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
            // O(1) skip for functions with no locks or atomic fields!
            if (!fn.has_locks_or_atomics &&
                fn.acquires_lock_id == kNoId &&
                fn.releases_lock_id == kNoId &&
                fn.requires_lock_id == kNoId) {
                continue;
            }
            verify_func(fn, diag);
        }
    }

private:
    // Trivially copyable bitmask lock-set state (zero std::set<std::string> allocs!).
    struct LockState {
        bool valid = false;
        BitSet<128> must_held{};  // intersection on merge: guaranteed held on ALL paths
        BitSet<128> may_held{};   // union on merge: possibly held on SOME path
        bool operator==(const LockState&) const noexcept = default;
    };

    void verify_func(const MirFunc<Arch>& fn, DiagEngine& diag) {
        if (fn.lock_names.size() > 128) {
            diag.error(gen::diag_id(gen::DiagCode::E0403), fn.span,
                       std::format("function '{}' references {} distinct locks (max 128 supported)",
                                   fn.name, fn.lock_names.size()));
            return;
        }
        ensure_effects_cache(fn);

        LockState entry;
        entry.valid = true;
        if (fn.requires_lock_id != kNoId && fn.requires_lock_id < 128) {
            entry.must_held.set(fn.requires_lock_id);
            entry.may_held.set(fn.requires_lock_id);
        }
        if (fn.releases_lock_id != kNoId && fn.releases_lock_id < 128) {
            entry.must_held.set(fn.releases_lock_id);
            entry.may_held.set(fn.releases_lock_id);
        }
        LockState bottom;

        auto transfer_inst = [&](std::size_t bi, std::size_t ii, const MirInst<Arch>& inst,
                                 LockState& st, bool emit_diags) {
            if (inst.is_raw_asm || (inst.unchecked_mask & CHK_LOCKS) != 0) return;
            const auto& eff = fn.effect(bi, ii);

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
                        if (m->field_guard_id != kNoId && m->field_guard_id < 128 &&
                            !st.must_held.test(m->field_guard_id)) {
                            diag.error(
                                gen::diag_id(gen::DiagCode::E0604), inst.span,
                                std::format("access to field guarded by '{}' without holding lock in '{}'",
                                            fn.lock_names[m->field_guard_id], fn.name));
                        }
                    }
                }
            }

            // 2. Check call lock annotations (`requires_lock`, `acquires`, `releases`)
            if (inst.call_meta != nullptr) {
                const auto& cm = *inst.call_meta;
                if (cm.requires_lock_id != kNoId && cm.requires_lock_id < 128 &&
                    !st.must_held.test(cm.requires_lock_id)) {
                    if (emit_diags) {
                        diag.error(
                            gen::diag_id(gen::DiagCode::E0604), inst.span,
                            std::format("call to '{}' requires holding lock '{}' in '{}'",
                                        cm.callee, fn.lock_names[cm.requires_lock_id], fn.name));
                    }
                }
                if (cm.acquires_lock_id != kNoId && cm.acquires_lock_id < 128) {
                    if (st.may_held.test(cm.acquires_lock_id)) {
                        if (emit_diags) {
                            diag.error(
                                gen::diag_id(gen::DiagCode::E0605), inst.span,
                                std::format("double-lock of '{}' via '{}' in '{}'",
                                            fn.lock_names[cm.acquires_lock_id], cm.callee, fn.name));
                        }
                    }
                    st.must_held.set(cm.acquires_lock_id);
                    st.may_held.set(cm.acquires_lock_id);
                }
                if (cm.releases_lock_id != kNoId && cm.releases_lock_id < 128) {
                    if (!st.must_held.test(cm.releases_lock_id)) {
                        if (emit_diags) {
                            diag.error(
                                gen::diag_id(gen::DiagCode::E0605), inst.span,
                                std::format("unlock of unheld lock '{}' via '{}' in '{}'",
                                            fn.lock_names[cm.releases_lock_id], cm.callee, fn.name));
                        }
                    }
                    st.must_held.reset(cm.releases_lock_id);
                    st.may_held.reset(cm.releases_lock_id);
                }
            }

            // 3. Check lock obligations on function exit
            if (emit_diags && eff.flow == gen::FlowKind::Ret) {
                st.may_held.for_each_set([&](std::size_t lid) {
                    bool allowed = (lid == fn.acquires_lock_id) || (lid == fn.requires_lock_id);
                    if (!allowed && lid < fn.lock_names.size()) {
                        diag.error(
                            gen::diag_id(gen::DiagCode::E0605), inst.span,
                            std::format("lock '{}' held on return from '{}' without being released",
                                        fn.lock_names[lid], fn.name));
                    }
                });
                if (fn.acquires_lock_id != kNoId && fn.acquires_lock_id < 128 &&
                    !st.must_held.test(fn.acquires_lock_id)) {
                    diag.error(
                        gen::diag_id(gen::DiagCode::E0605), inst.span,
                        std::format("function '{}' declared acquires('{}') returns without holding lock",
                                    fn.name, fn.lock_names[fn.acquires_lock_id]));
                }
            }
        };

        auto transfer_block = [&](BlockId bid, const LockState& in_st) -> LockState {
            LockState st = in_st;
            const auto& insts = fn.blocks[bid.raw].insts;
            for (std::size_t ii = 0; ii < insts.size(); ++ii) {
                transfer_inst(bid.raw, ii, insts[ii], st, false);
            }
            return st;
        };

        auto join = [](const LockState& a, const LockState& b) noexcept -> LockState {
            if (!a.valid) return b;
            if (!b.valid) return a;
            LockState r;
            r.valid = true;
            r.must_held = a.must_held & b.must_held;
            r.may_held = a.may_held | b.may_held;
            return r;
        };

        auto df = solve_forward<Arch>(fn, entry, bottom, transfer_block, join);
        const auto& reach = get_reachable(fn);
        for (std::size_t bi = 0; bi < fn.blocks.size(); ++bi) {
            if (!reach[bi]) continue;
            LockState st = df.in[bi];
            const auto& insts = fn.blocks[bi].insts;
            for (std::size_t ii = 0; ii < insts.size(); ++ii) {
                transfer_inst(bi, ii, insts[ii], st, true);
            }
        }
    }
};

}  // namespace aw::mir
