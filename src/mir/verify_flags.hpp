#pragma once

#include "diag_table.hpp"
#include "mir/cfg.hpp"
#include "mir/dataflow.hpp"
#include "mir/mir.hpp"

#include <format>
#include <unordered_map>

namespace aw::mir {

template <arch::TargetArch Arch>
class FlagVerifyPass {
public:
    [[nodiscard]] std::string_view name() const noexcept { return "verify-flags"; }

    void run(MirModule<Arch>& mod, DiagEngine& diag) {
        for (const auto& fn : mod.functions) {
            if (fn.is_extern || fn.blocks.empty()) continue;
            if ((fn.unchecked_mask & CHK_FLAGS) != 0) continue;
            verify_func(fn, diag);
        }
    }

private:
    struct FlagHandleState {
        arch::FlagMask valid_bits = 0;
        arch::FlagMask producer_undef = 0;
        SourceSpan producer_span{};
        SourceSpan clobber_span{};
        std::string clobber_mn;

        bool operator==(const FlagHandleState& o) const noexcept {
            return valid_bits == o.valid_bits && producer_undef == o.producer_undef;
        }
    };

    struct FlagState {
        bool valid = false;
        std::unordered_map<std::string, FlagHandleState> handles;
        bool operator==(const FlagState& o) const noexcept {
            return valid == o.valid && handles == o.handles;
        }
    };

    void verify_func(const MirFunc<Arch>& fn, DiagEngine& diag) {
        FlagState entry;
        entry.valid = true;
        FlagState bottom;

        auto transfer_inst = [&](const MirInst<Arch>& inst, FlagState& st, bool emit_diags) {
            auto eff = inst_effects(inst);
            bool skip = inst.is_raw_asm || (inst.unchecked_mask & CHK_FLAGS) != 0;

            // Check consumption of a bound flag handle (`je cmp_flags, .equal`) BEFORE updating
            if (!skip && emit_diags && !inst.flag_in.empty()) {
                auto it = st.handles.find(inst.flag_in);
                if (it == st.handles.end()) {
                    diag.error(gen::diag_id(gen::DiagCode::E0502), inst.span,
                               std::format("flag handle '{}' not established on all paths",
                                           inst.flag_in));
                } else {
                    const auto& h = it->second;
                    arch::FlagMask needed = eff.flags_read;
                    if ((needed & h.producer_undef) != 0) {
                        diag.error(gen::diag_id(gen::DiagCode::E0503), inst.span,
                                   std::format("instruction '{}' reads flag bit left undefined by '{}'",
                                               inst.mnemonic, inst.flag_in));
                    } else if ((needed & h.valid_bits) != needed) {
                        Diagnostic d;
                        d.code = std::string(gen::diag_id(gen::DiagCode::E0502));
                        d.severity = DiagSeverity::Error;
                        d.message = std::format(
                            "CPU flags bound to '{}' were overwritten before '{}'",
                            inst.flag_in, inst.mnemonic);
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

            // Any flag bit written or made undefined invalidates those bits on ALL active handles!
            arch::FlagMask touched = static_cast<arch::FlagMask>(eff.flags_write | eff.flags_undef);
            if (touched != 0) {
                for (auto& [k, h] : st.handles) {
                    if ((h.valid_bits & touched) != 0) {
                        h.valid_bits = static_cast<arch::FlagMask>(h.valid_bits & ~touched);
                        h.clobber_span = inst.span;
                        h.clobber_mn = inst.mnemonic;
                    }
                }
            }

            // Bind new flag handle (`cmp a, b -> cmp_flags`)
            if (!inst.flag_out.empty()) {
                FlagHandleState hs;
                hs.valid_bits = eff.flags_write;
                hs.producer_undef = eff.flags_undef;
                hs.producer_span = inst.span;
                st.handles[inst.flag_out] = hs;
            }
        };

        auto transfer_block = [&](BlockId bid, const FlagState& in_st) -> FlagState {
            FlagState st = in_st;
            for (const auto& inst : fn.blocks[bid.raw].insts) transfer_inst(inst, st, false);
            return st;
        };

        auto join = [](const FlagState& a, const FlagState& b) -> FlagState {
            if (!a.valid) return b;
            if (!b.valid) return a;
            FlagState r;
            r.valid = true;
            for (const auto& [k, ha] : a.handles) {
                if (auto it = b.handles.find(k); it != b.handles.end()) {
                    FlagHandleState m = ha;
                    m.valid_bits = static_cast<arch::FlagMask>(ha.valid_bits & it->second.valid_bits);
                    m.producer_undef =
                        static_cast<arch::FlagMask>(ha.producer_undef | it->second.producer_undef);
                    r.handles[k] = m;
                }
            }
            return r;
        };

        auto df = solve_forward<Arch>(fn, entry, bottom, transfer_block, join);
        auto reach = compute_reachable(fn);
        for (std::size_t bi = 0; bi < fn.blocks.size(); ++bi) {
            if (!reach[bi]) continue;
            FlagState st = df.in[bi];
            for (const auto& inst : fn.blocks[bi].insts) transfer_inst(inst, st, true);
        }
    }
};

}  // namespace aw::mir
