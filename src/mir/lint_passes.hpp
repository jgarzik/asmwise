#pragma once

#include "diag_table.hpp"
#include "mir/cfg.hpp"
#include "mir/mir.hpp"

#include <format>

namespace aw::mir {

// Advisory microarchitecture & code-quality lints (warnings only, never rewrites code).
// - W0001: partial-register write (e.g. 8-bit/16-bit write on x86-64)
// - W0002: suboptimal zeroing (`mov r64, 0` instead of `zero r` / 32-bit xor)
// - W0003: redundant register-to-register self-move (`mov r, r`)
// - W0004: unreachable block after unconditional control transfer
template <arch::TargetArch Arch>
class MicroarchLintPass {
public:
    [[nodiscard]] std::string_view name() const noexcept { return "lint-microarch"; }

    void run(MirModule<Arch>& mod, DiagEngine& diag) {
        for (const auto& fn : mod.functions) {
            if (fn.is_extern || fn.blocks.empty()) continue;
            ensure_effects_cache(fn);
            const auto& reach = get_reachable(fn);

            for (std::size_t bi = 0; bi < fn.blocks.size(); ++bi) {
                const auto& blk = fn.blocks[bi];
                if (!reach[bi] && !blk.insts.empty()) {
                    diag.warning(
                        gen::diag_id(gen::DiagCode::W0004), blk.insts[0].span,
                        std::format("unreachable block '{}' in '{}'", blk.label, fn.name));
                    continue;
                }

                const auto& insts = blk.insts;
                for (std::size_t ii = 0; ii < insts.size(); ++ii) {
                    const auto& inst = insts[ii];
                    if (inst.is_raw_asm) continue;
                    const auto& eff = fn.effect(bi, ii);

                    if (eff.lint_partial_reg) {
                        diag.warning(
                            gen::diag_id(gen::DiagCode::W0001), inst.span,
                            std::format("partial-register write '{}' may incur false dependency",
                                        inst.mnemonic));
                    }

                    if (inst.mnemonic == "mov" && inst.ops.size() == 2) {
                        auto* d = std::get_if<PhysRegOp<Arch>>(&inst.ops[0]);
                        auto* s = std::get_if<PhysRegOp<Arch>>(&inst.ops[1]);
                        if (d && s && d->reg == s->reg) {
                            diag.warning(
                                gen::diag_id(gen::DiagCode::W0003), inst.span,
                                std::format("redundant self-move 'mov {}, {}'",
                                            Arch::reg_info(d->reg).name,
                                            Arch::reg_info(s->reg).name));
                        }
                        if constexpr (std::is_same_v<Arch, arch::X86_64>) {
                            auto* im = std::get_if<ImmOp>(&inst.ops[1]);
                            if (d && im && im->symbol.empty() && im->value == 0 &&
                                Arch::reg_info(d->reg).bits == 64) {
                                diag.warning(
                                    gen::diag_id(gen::DiagCode::W0002), inst.span,
                                    std::format("suboptimal 64-bit zeroing 'mov {}, 0'",
                                                Arch::reg_info(d->reg).name),
                                    "", "use 'zero reg' (xor 32-bit) or 'zero.noflags reg'");
                            }
                        }
                    }
                }
            }
        }
    }
};

}  // namespace aw::mir
