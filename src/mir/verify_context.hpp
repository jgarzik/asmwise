#pragma once

#include "diag_table.hpp"
#include "mir/cfg.hpp"
#include "mir/mir.hpp"

#include <algorithm>
#include <format>

namespace aw::mir {

// Verifies custom execution context contracts (`context Ctx { pinned ... exit: ... }` + `handler`).
template <arch::TargetArch Arch>
class ContextVerifyPass {
public:
    [[nodiscard]] std::string_view name() const noexcept { return "verify-context"; }

    void run(MirModule<Arch>& mod, DiagEngine& diag) {
        for (const auto& fn : mod.functions) {
            if (!fn.is_handler || fn.blocks.empty()) continue;
            if ((fn.unchecked_mask & CHK_STACK) != 0 && (fn.unchecked_mask & CHK_LIVENESS) != 0) {
                continue;
            }
            verify_handler(fn, diag);
        }
    }

private:
    void verify_handler(const MirFunc<Arch>& fn, DiagEngine& diag) {
        auto reach = compute_reachable(fn);
        bool has_exit = false;

        for (std::size_t bi = 0; bi < fn.blocks.size(); ++bi) {
            if (!reach[bi]) continue;
            for (const auto& inst : fn.blocks[bi].insts) {
                if (inst.is_raw_asm) continue;
                auto eff = inst_effects(inst);

                // Pinned registers must not be clobbered by calls or overwritten without preservation
                if (eff.clobbers.intersects(fn.pinned_units)) {
                    diag.error(
                        gen::diag_id(gen::DiagCode::E0405), inst.span,
                        std::format("handler '{}' clobbers pinned register of context '{}'",
                                    fn.name, fn.context_name));
                }

                // Check permitted exit mechanisms!
                if (eff.flow == gen::FlowKind::Ret) {
                    has_exit = true;
                    if (!fn.allowed_exits.empty() &&
                        std::find(fn.allowed_exits.begin(), fn.allowed_exits.end(), "ret") ==
                            fn.allowed_exits.end()) {
                        diag.error(
                            gen::diag_id(gen::DiagCode::E0405), inst.span,
                            std::format("handler '{}' exits via 'ret', which is not an allowed exit of context '{}'",
                                        fn.name, fn.context_name));
                    }
                } else if (eff.flow == gen::FlowKind::BranchUncond) {
                    for (const auto& op : inst.ops) {
                        if (auto* lbl = std::get_if<LabelOp>(&op);
                            lbl && !lbl->target.is_valid()) {
                            has_exit = true;
                            if (!fn.allowed_exits.empty() &&
                                std::find(fn.allowed_exits.begin(), fn.allowed_exits.end(),
                                          lbl->name) == fn.allowed_exits.end()) {
                                diag.error(
                                    gen::diag_id(gen::DiagCode::E0405), inst.span,
                                    std::format("handler '{}' jumps to '{}', which is not a declared exit of context '{}'",
                                                fn.name, lbl->name, fn.context_name));
                            }
                        }
                    }
                }
            }
        }

        if (!has_exit && !fn.allowed_exits.empty()) {
            diag.error(
                gen::diag_id(gen::DiagCode::E0405), fn.span,
                std::format("handler '{}' falls off the end without exiting through context '{}'",
                            fn.name, fn.context_name));
        }
    }
};

}  // namespace aw::mir
