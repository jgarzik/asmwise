#pragma once

#include "diag_table.hpp"
#include "mir/cfg.hpp"
#include "mir/dataflow.hpp"
#include "mir/mir.hpp"

#include <format>

namespace aw::mir {

template <arch::TargetArch Arch>
class LivenessVerifyPass {
public:
    [[nodiscard]] std::string_view name() const noexcept { return "verify-liveness"; }

    void run(MirModule<Arch>& mod, DiagEngine& diag) {
        for (const auto& fn : mod.functions) {
            if (fn.is_extern || fn.blocks.empty()) continue;
            if ((fn.unchecked_mask & CHK_LIVENESS) != 0) continue;
            verify_func(fn, diag);
        }
    }

private:
    // Trivially copyable liveness state — zero std::string / std::format in dataflow hot path!
    struct LiveState {
        bool valid = false;
        arch::UnitMask initialized{};
        arch::UnitMask clobbered{};  // recently clobbered (invalidated until rewritten)
        SourceSpan last_clobber_span{};
        const CallMeta* last_clobber_call = nullptr;

        bool operator==(const LiveState& o) const noexcept {
            return valid == o.valid && initialized == o.initialized && clobbered == o.clobbered;
        }
    };

    void verify_func(const MirFunc<Arch>& fn, DiagEngine& diag) {
        ensure_effects_cache(fn);

        LiveState entry;
        entry.valid = true;
        entry.initialized = fn.entry_live_units;
        LiveState bottom;

        auto transfer_inst = [&](std::size_t bi, std::size_t ii, const MirInst<Arch>& inst,
                                 LiveState& st, bool emit_diags) {
            const auto& eff = fn.effect(bi, ii);
            if (inst.is_raw_asm || (inst.unchecked_mask & CHK_LIVENESS) != 0) {
                st.initialized |= eff.writes;
                st.clobbered = st.clobbered.difference(eff.writes);
                return;
            }

            // Check reads BEFORE writes!
            if (emit_diags && eff.reads.any()) {
                arch::UnitMask clob_read = eff.reads & st.clobbered;
                if (clob_read.any()) {
                    Diagnostic d;
                    d.code = std::string(gen::diag_id(gen::DiagCode::E0501));
                    d.severity = DiagSeverity::Error;
                    d.message = std::format(
                        "use of register invalidated by clobber{} in '{}'",
                        inst.use_binding.empty() ? "" : std::format(" ('{}')", inst.use_binding),
                        fn.name);
                    if (inst.span.is_valid()) {
                        d.labels.push_back(DiagLabel{inst.span, "value no longer valid here", true});
                    }
                    if (st.last_clobber_span.is_valid()) {
                        std::string clob_msg =
                            st.last_clobber_call != nullptr
                                ? std::format("call '{}' may clobber caller-saved registers",
                                              st.last_clobber_call->callee)
                                : "clobbered here";
                        d.labels.push_back(DiagLabel{st.last_clobber_span, std::move(clob_msg), false});
                    }
                    diag.emit(std::move(d));
                } else {
                    arch::UnitMask uninit = eff.reads.difference(st.initialized);
                    if (uninit.any()) {
                        diag.error(
                            gen::diag_id(gen::DiagCode::E0500), inst.span,
                            std::format("use of uninitialized register in '{}'", fn.name));
                    }
                }
            }

            // Apply clobbers (e.g. call / macro clobbers), then writes (e.g. return value!)
            if (eff.clobbers.any()) {
                st.clobbered |= (eff.clobbers & st.initialized);
                st.initialized = st.initialized.difference(eff.clobbers);
                st.last_clobber_span = inst.span;
                st.last_clobber_call = inst.call_meta;
            }

            // A call establishes its callee ABI return register(s) (int + fp) as initialized!
            if (inst.call_meta != nullptr) {
                const auto& abi = gen::abi_desc(inst.call_meta->callee_abi);
                for (uint8_t i = 0; i < abi.int_ret_count; ++i) {
                    auto rr = static_cast<typename Arch::Reg>(abi.int_rets[i]);
                    arch::UnitMask rm = Arch::reg_write_mask(rr);
                    st.initialized |= rm;
                    st.clobbered = st.clobbered.difference(rm);
                }
                for (uint8_t i = 0; i < abi.fp_ret_count; ++i) {
                    auto rr = static_cast<typename Arch::Reg>(abi.fp_rets[i]);
                    arch::UnitMask rm = Arch::reg_write_mask(rr);
                    st.initialized |= rm;
                    st.clobbered = st.clobbered.difference(rm);
                }
            }

            if (eff.writes.any()) {
                st.initialized |= eff.writes;
                st.clobbered = st.clobbered.difference(eff.writes);
            }
        };

        auto transfer_block = [&](BlockId bid, const LiveState& in_st) -> LiveState {
            LiveState st = in_st;
            const auto& insts = fn.blocks[bid.raw].insts;
            for (std::size_t ii = 0; ii < insts.size(); ++ii) {
                transfer_inst(bid.raw, ii, insts[ii], st, false);
            }
            return st;
        };

        auto join = [](const LiveState& a, const LiveState& b) noexcept -> LiveState {
            if (!a.valid) return b;
            if (!b.valid) return a;
            LiveState r;
            r.valid = true;
            r.initialized = a.initialized & b.initialized;
            r.clobbered = a.clobbered | b.clobbered;
            r.last_clobber_span = a.clobbered.any() ? a.last_clobber_span : b.last_clobber_span;
            r.last_clobber_call = a.clobbered.any() ? a.last_clobber_call : b.last_clobber_call;
            return r;
        };

        auto df = solve_forward<Arch>(fn, entry, bottom, transfer_block, join);
        const auto& reach = get_reachable(fn);
        for (std::size_t bi = 0; bi < fn.blocks.size(); ++bi) {
            if (!reach[bi]) continue;
            LiveState st = df.in[bi];
            const auto& insts = fn.blocks[bi].insts;
            for (std::size_t ii = 0; ii < insts.size(); ++ii) {
                transfer_inst(bi, ii, insts[ii], st, true);
            }
        }
    }
};

}  // namespace aw::mir
