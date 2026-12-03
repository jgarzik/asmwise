#pragma once

#include "diag_table.hpp"
#include "mir/cfg.hpp"
#include "mir/dataflow.hpp"
#include "mir/mir.hpp"

#include <format>
#include <string_view>
#include <vector>

namespace aw::mir {

template <arch::TargetArch Arch>
class FlagVerifyPass {
public:
    [[nodiscard]] std::string_view name() const noexcept { return "verify-flags"; }

    void run(MirModule<Arch>& mod, DiagEngine& diag) {
        for (const auto& fn : mod.functions) {
            if (fn.is_extern || fn.blocks.empty()) continue;
            if ((fn.unchecked_mask & CHK_FLAGS) != 0) continue;
            // O(1) skip for functions with no bound flag handles!
            if (!fn.has_flag_handles || fn.flag_names.empty()) continue;
            verify_func(fn, diag);
        }
    }

private:
    struct FlagHandleState {
        bool present = false;
        arch::FlagMask valid_bits = 0;
        arch::FlagMask producer_undef = 0;
        SourceSpan producer_span{};
        SourceSpan clobber_span{};
        std::string_view clobber_mn{};

        bool operator==(const FlagHandleState& o) const noexcept {
            return present == o.present && valid_bits == o.valid_bits &&
                   producer_undef == o.producer_undef;
        }
    };

    // Dense flat array indexed by uint16_t flag_id (zero hash-map / std::string churn!).
    struct FlagState {
        bool valid = false;
        std::vector<FlagHandleState> handles;
        bool operator==(const FlagState& o) const noexcept {
            return valid == o.valid && handles == o.handles;
        }
    };

    void verify_func(const MirFunc<Arch>& fn, DiagEngine& diag) {
        ensure_effects_cache(fn);
        const std::size_t num_flags = fn.flag_names.size();

        FlagState entry;
        entry.valid = true;
        entry.handles.resize(num_flags);
        FlagState bottom;
        bottom.handles.resize(num_flags);

        auto transfer_inst = [&](std::size_t bi, std::size_t ii, const MirInst<Arch>& inst,
                                 FlagState& st, bool emit_diags) {
            const auto& eff = fn.effect(bi, ii);
            bool skip = inst.is_raw_asm || (inst.unchecked_mask & CHK_FLAGS) != 0;

            if (!skip && emit_diags && inst.flag_in_id != kNoId) {
                const auto& h = st.handles[inst.flag_in_id];
                std::string_view fname = fn.flag_names[inst.flag_in_id];
                if (!h.present) {
                    diag.error(gen::diag_id(gen::DiagCode::E0502), inst.span,
                               std::format("flag handle '{}' not established on all paths", fname));
                } else {
                    arch::FlagMask needed = eff.flags_read;
                    if ((needed & h.producer_undef) != 0) {
                        diag.error(gen::diag_id(gen::DiagCode::E0503), inst.span,
                                   std::format("instruction '{}' reads flag bit left undefined by '{}'",
                                               inst.mnemonic, fname));
                    } else if ((needed & h.valid_bits) != needed) {
                        Diagnostic d;
                        d.code = std::string(gen::diag_id(gen::DiagCode::E0502));
                        d.severity = DiagSeverity::Error;
                        d.message = std::format(
                            "CPU flags bound to '{}' were overwritten before '{}'",
                            fname, inst.mnemonic);
                        if (inst.span.is_valid()) {
                            d.labels.push_back(DiagLabel{inst.span, "flag handle consumed here", true});
                        }
                        if (h.clobber_span.is_valid()) {
                            d.labels.push_back(DiagLabel{
                                h.clobber_span,
                                std::format("'{}' overwrote required flags here", h.clobber_mn),
                                false,
                            });
                        }
                        diag.emit(std::move(d));
                    }
                }
            }

            arch::FlagMask touched = static_cast<arch::FlagMask>(eff.flags_write | eff.flags_undef);
            if (touched != 0) {
                for (auto& h : st.handles) {
                    if (h.present && (h.valid_bits & touched) != 0) {
                        h.valid_bits = static_cast<arch::FlagMask>(h.valid_bits & ~touched);
                        h.clobber_span = inst.span;
                        h.clobber_mn = inst.mnemonic;
                    }
                }
            }

            if (inst.flag_out_id != kNoId) {
                auto& hs = st.handles[inst.flag_out_id];
                hs.present = true;
                hs.valid_bits = eff.flags_write;
                hs.producer_undef = eff.flags_undef;
                hs.producer_span = inst.span;
                hs.clobber_span = {};
                hs.clobber_mn = {};
            }
        };

        auto transfer_block = [&](BlockId bid, const FlagState& in_st) -> FlagState {
            FlagState st = in_st;
            const auto& insts = fn.blocks[bid.raw].insts;
            for (std::size_t ii = 0; ii < insts.size(); ++ii) {
                transfer_inst(bid.raw, ii, insts[ii], st, false);
            }
            return st;
        };

        auto join = [&](const FlagState& a, const FlagState& b) -> FlagState {
            if (!a.valid) return b;
            if (!b.valid) return a;
            FlagState r;
            r.valid = true;
            r.handles.resize(num_flags);
            for (std::size_t i = 0; i < num_flags; ++i) {
                if (a.handles[i].present && b.handles[i].present) {
                    auto& dst = r.handles[i];
                    dst = a.handles[i];
                    dst.valid_bits =
                        static_cast<arch::FlagMask>(a.handles[i].valid_bits & b.handles[i].valid_bits);
                    dst.producer_undef = static_cast<arch::FlagMask>(
                        a.handles[i].producer_undef | b.handles[i].producer_undef);
                }
            }
            return r;
        };

        auto df = solve_forward<Arch>(fn, entry, bottom, transfer_block, join);
        const auto& reach = get_reachable(fn);
        for (std::size_t bi = 0; bi < fn.blocks.size(); ++bi) {
            if (!reach[bi]) continue;
            FlagState st = df.in[bi];
            const auto& insts = fn.blocks[bi].insts;
            for (std::size_t ii = 0; ii < insts.size(); ++ii) {
                transfer_inst(bi, ii, insts[ii], st, true);
            }
        }
    }
};

}  // namespace aw::mir
