#pragma once

#include "abi_tables.hpp"
#include "diag_table.hpp"
#include "mir/cfg.hpp"
#include "mir/dataflow.hpp"
#include "mir/mir.hpp"

#include <format>
#include <string_view>

namespace aw::mir {

template <arch::TargetArch Arch>
class ResultVerifyPass {
public:
    [[nodiscard]] std::string_view name() const noexcept { return "verify-results"; }

    void run(MirModule<Arch>& mod, DiagEngine& diag) {
        for (const auto& fn : mod.functions) {
            if (fn.is_extern || fn.blocks.empty()) continue;
            if ((fn.unchecked_mask & CHK_RESULTS) != 0) continue;
            if (!fn.has_must_check) continue;
            verify_func(fn, diag);
        }
    }

private:
    enum class CheckPhase : uint8_t { Clean = 0, Unchecked = 1, Tested = 2 };

    // Trivially copyable state (std::string_view callee instead of std::string!).
    struct ResState {
        bool valid = false;
        CheckPhase phase = CheckPhase::Clean;
        SourceSpan call_span{};
        std::string_view callee{};
        bool operator==(const ResState& o) const noexcept {
            return valid == o.valid && phase == o.phase;
        }
    };

    void verify_func(const MirFunc<Arch>& fn, DiagEngine& diag) {
        ensure_effects_cache(fn);
        const auto& abi = gen::abi_desc(fn.abi);
        auto ret_reg = static_cast<typename Arch::Reg>(abi.int_rets[0]);
        const arch::UnitMask ret_mask = Arch::reg_unit_mask(ret_reg);

        ResState entry;
        entry.valid = true;
        ResState bottom;

        auto transfer_inst = [&](std::size_t bi, std::size_t ii, const MirInst<Arch>& inst,
                                 ResState& st, bool emit_diags) {
            bool skip = inst.is_raw_asm || (inst.unchecked_mask & CHK_RESULTS) != 0;
            const auto& eff = fn.effect(bi, ii);

            if (!skip && st.phase != CheckPhase::Clean) {
                bool is_test_on_ret =
                    (inst.mnemonic == "test" || inst.mnemonic == "cmp" ||
                     inst.mnemonic == "cbz" || inst.mnemonic == "cbnz" ||
                     inst.mnemonic == "subs") &&
                    eff.reads.intersects(ret_mask);

                if (is_test_on_ret) {
                    if (inst.mnemonic == "cbz" || inst.mnemonic == "cbnz") {
                        st.phase = CheckPhase::Clean;
                    } else {
                        st.phase = CheckPhase::Tested;
                    }
                    return;
                }

                if (st.phase == CheckPhase::Tested && eff.flow == gen::FlowKind::BranchCond) {
                    st.phase = CheckPhase::Clean;
                    return;
                }

                bool uses_mem_base = false;
                for (const auto& op : inst.ops) {
                    if (auto* m = std::get_if<MemOp<Arch>>(&op)) {
                        if (m->base.has_value() && Arch::reg_unit_mask(*m->base).intersects(ret_mask)) {
                            uses_mem_base = true;
                        }
                    }
                }
                bool drops_or_uses = uses_mem_base || eff.writes.intersects(ret_mask) ||
                                     eff.flow == gen::FlowKind::Ret;
                if (drops_or_uses && st.phase == CheckPhase::Unchecked) {
                    if (emit_diags) {
                        Diagnostic d;
                        d.code = std::string(gen::diag_id(gen::DiagCode::E0504));
                        d.severity = DiagSeverity::Error;
                        d.message = std::format(
                            "unchecked must_check return value from '{}' used or dropped",
                            st.callee);
                        if (inst.span.is_valid()) {
                            d.labels.push_back(DiagLabel{inst.span, "used/dropped without failure check", true});
                        }
                        if (st.call_span.is_valid()) {
                            d.labels.push_back(DiagLabel{st.call_span, "must_check call originated here", false});
                        }
                        d.help = "test and branch on the return value, use 'call ... else .error', or prefix with 'ignore_result'";
                        diag.emit(std::move(d));
                    }
                    st.phase = CheckPhase::Clean;
                }
            }

            if (inst.call_meta != nullptr && inst.call_meta->must_check &&
                !inst.call_meta->ignore_result) {
                st.phase = CheckPhase::Unchecked;
                st.call_span = inst.span;
                st.callee = inst.call_meta->callee;
            }
        };

        auto transfer_block = [&](BlockId bid, const ResState& in_st) -> ResState {
            ResState st = in_st;
            const auto& insts = fn.blocks[bid.raw].insts;
            for (std::size_t ii = 0; ii < insts.size(); ++ii) {
                transfer_inst(bid.raw, ii, insts[ii], st, false);
            }
            return st;
        };

        auto join = [](const ResState& a, const ResState& b) noexcept -> ResState {
            if (!a.valid) return b;
            if (!b.valid) return a;
            ResState r = a;
            if (a.phase == CheckPhase::Unchecked || b.phase == CheckPhase::Unchecked) {
                r.phase = CheckPhase::Unchecked;
                if (a.phase != CheckPhase::Unchecked) {
                    r.call_span = b.call_span;
                    r.callee = b.callee;
                }
            } else if (a.phase == CheckPhase::Tested || b.phase == CheckPhase::Tested) {
                r.phase = CheckPhase::Tested;
            } else {
                r.phase = CheckPhase::Clean;
            }
            return r;
        };

        auto df = solve_forward<Arch>(fn, entry, bottom, transfer_block, join);
        const auto& reach = get_reachable(fn);
        for (std::size_t bi = 0; bi < fn.blocks.size(); ++bi) {
            if (!reach[bi]) continue;
            ResState st = df.in[bi];
            const auto& insts = fn.blocks[bi].insts;
            for (std::size_t ii = 0; ii < insts.size(); ++ii) {
                transfer_inst(bi, ii, insts[ii], st, true);
            }
        }
    }
};

}  // namespace aw::mir
