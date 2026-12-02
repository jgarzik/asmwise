#pragma once

#include "mir/cfg.hpp"
#include "mir/mir.hpp"

#include <algorithm>
#include <format>
#include <vector>

namespace aw::mir {

// Opt-in safe optimizer passes (enabled ONLY via `-O1` / `--optimize`, `fn ... optimize`,
// or scoped `optimize { ... }` blocks — default mode leaves programmer instructions untouched!).
//
// Transformations:
// 1. Peephole redundant self-move elimination (`mov r, r`)
// 2. x86-64 encoding shortening (`mov r64, 0` -> `xor r32, r32` ONLY when CPU flags are provably
//    dead via backward CFG liveness, `mov r64, imm32u` -> `mov r32, imm32u`)
// 3. Dead unreachable block elimination (DCE)
// 4. Hot/Cold block layout (materializes explicit fallthrough jumps before sinking `is_cold`
//    blocks to function tail so fallthrough semantics are strictly preserved)
// 5. Jump-to-next-block elimination (`jmp .next` / `b .next`)
template <arch::TargetArch Arch>
class OptInOptimizerPass {
public:
    explicit OptInOptimizerPass(bool global_opt) : global_opt_(global_opt) {}

    [[nodiscard]] std::string_view name() const noexcept { return "opt-in-passes"; }

    void run(MirModule<Arch>& mod, DiagEngine&) {
        for (auto& fn : mod.functions) {
            if (fn.is_extern || fn.blocks.empty()) continue;
            bool fn_opt = global_opt_ || fn.optimize;

            // Compute backward CFG flag liveness before peephole so `mov r64, 0 -> xor r32, r32`
            // NEVER clobbers live flags (including across basic block boundaries).
            CfgBuildPass<Arch>::build_func_cfg(fn);
            const std::size_t nb = fn.blocks.size();
            std::vector<uint8_t> blk_flag_use(nb, 0);
            std::vector<uint8_t> blk_flag_def(nb, 0);
            for (std::size_t bi = 0; bi < nb; ++bi) {
                uint8_t defs = 0;
                uint8_t uses = 0;
                for (const auto& inst : fn.blocks[bi].insts) {
                    auto eff = inst_effects(inst);
                    uses |= static_cast<uint8_t>(eff.flags_read & ~defs);
                    defs |= static_cast<uint8_t>(eff.flags_write | eff.flags_undef);
                }
                blk_flag_use[bi] = uses;
                blk_flag_def[bi] = defs;
            }
            std::vector<uint8_t> flag_live_in(nb, 0);
            std::vector<uint8_t> flag_live_out(nb, 0);
            bool fchanged = true;
            while (fchanged) {
                fchanged = false;
                for (std::size_t bi = nb; bi-- > 0;) {
                    uint8_t out = 0;
                    for (BlockId s : fn.blocks[bi].succs) out |= flag_live_in[s.raw];
                    uint8_t in = static_cast<uint8_t>(blk_flag_use[bi] | (out & ~blk_flag_def[bi]));
                    if (out != flag_live_out[bi] || in != flag_live_in[bi]) {
                        flag_live_out[bi] = out;
                        flag_live_in[bi] = in;
                        fchanged = true;
                    }
                }
            }

            // 1 & 2. Peephole + Encoding Shortening (per-instruction opt-in aware!)
            for (std::size_t bi = 0; bi < nb; ++bi) {
                auto& blk = fn.blocks[bi];
                const std::size_t ni = blk.insts.size();
                // Compute per-instruction flags_live_after via backward walk from flag_live_out[bi]
                std::vector<uint8_t> flags_live_after(ni, 0);
                uint8_t flive = flag_live_out[bi];
                for (std::size_t ii = ni; ii-- > 0;) {
                    flags_live_after[ii] = flive;
                    auto eff = inst_effects(blk.insts[ii]);
                    flive = static_cast<uint8_t>(
                        (flive & ~(eff.flags_write | eff.flags_undef)) | eff.flags_read);
                }

                std::vector<MirInst<Arch>> kept;
                kept.reserve(ni);
                bool flags_bound = false;

                for (std::size_t ii = 0; ii < ni; ++ii) {
                    auto& inst = blk.insts[ii];
                    if (!inst.flag_out.empty()) flags_bound = true;
                    if (!inst.flag_in.empty()) flags_bound = false;

                    bool opt_here = (fn_opt || inst.in_optimize) && !inst.is_raw_asm;
                    if (opt_here && inst.mnemonic == "mov" && inst.ops.size() == 2) {
                        auto* d = std::get_if<PhysRegOp<Arch>>(&inst.ops[0]);
                        auto* s = std::get_if<PhysRegOp<Arch>>(&inst.ops[1]);
                        if (d && s && d->reg == s->reg) {
                            continue;  // eliminate redundant `mov r, r`
                        }

                        if constexpr (std::is_same_v<Arch, arch::X86_64>) {
                            auto* im = std::get_if<ImmOp>(&inst.ops[1]);
                            if (d && im && im->symbol.empty() &&
                                Arch::reg_info(d->reg).bits == 64 &&
                                Arch::reg_info(d->reg).bank == gen::x86_64::RegBank::Gpr) {
                                auto r32 = Arch::subreg(d->reg, 32);
                                if (r32.has_value()) {
                                    if (im->value == 0 && !flags_bound &&
                                        flags_live_after[ii] == 0) {
                                        // `mov r64, 0` (7B) -> `xor r32, r32` (2-3B)
                                        inst.mnemonic = "xor";
                                        inst.ops = {PhysRegOp<Arch>{*r32}, PhysRegOp<Arch>{*r32}};
                                    } else if (im->value > 0 && im->value <= 0x7FFFFFFFLL) {
                                        // `mov r64, imm32` (7B) -> `mov r32, imm32` (5-6B, zero-extends!)
                                        inst.ops[0] = PhysRegOp<Arch>{*r32};
                                    }
                                }
                            }
                        }
                    }
                    kept.push_back(std::move(inst));
                }
                blk.insts = std::move(kept);
            }

            if (!fn_opt) continue;

            // 3. Dead unreachable block elimination (DCE)
            CfgBuildPass<Arch>::build_func_cfg(fn);
            auto reach = compute_reachable(fn);
            // Before removing dead blocks or reordering, materialize explicit fallthrough jumps
            // on any live block whose physical fallthrough target is a live block.
            for (std::size_t bi = 0; bi + 1 < fn.blocks.size(); ++bi) {
                if (!reach[bi] || !reach[bi + 1]) continue;
                auto& blk = fn.blocks[bi];
                bool falls_through = true;
                if (!blk.insts.empty()) {
                    auto flow = inst_effects(blk.insts.back()).flow;
                    if (flow == gen::FlowKind::BranchUncond ||
                        flow == gen::FlowKind::IndirectJump ||
                        flow == gen::FlowKind::Ret ||
                        flow == gen::FlowKind::Trap) {
                        falls_through = false;
                    }
                }
                if (falls_through) {
                    if (fn.blocks[bi + 1].label.empty()) {
                        fn.blocks[bi + 1].label = std::format(".__ft_{}", bi + 1);
                    }
                    MirInst<Arch> jmp;
                    jmp.mnemonic = std::is_same_v<Arch, arch::X86_64> ? "jmp" : "b";
                    jmp.ops = {LabelOp{fn.blocks[bi + 1].label, BlockId::invalid()}};
                    jmp.span = blk.insts.empty() ? fn.span : blk.insts.back().span;
                    blk.insts.push_back(std::move(jmp));
                }
            }

            std::vector<MirBlock<Arch>> live_blocks;
            for (std::size_t bi = 0; bi < fn.blocks.size(); ++bi) {
                if (reach[bi]) live_blocks.push_back(std::move(fn.blocks[bi]));
            }
            fn.blocks = std::move(live_blocks);

            // 4. Hot/Cold block layout (keep entry at index 0, sink `is_cold` blocks to tail)
            if (fn.blocks.size() > 2) {
                std::vector<MirBlock<Arch>> hot, cold;
                hot.push_back(std::move(fn.blocks[0]));
                for (std::size_t bi = 1; bi < fn.blocks.size(); ++bi) {
                    if (fn.blocks[bi].is_cold) cold.push_back(std::move(fn.blocks[bi]));
                    else hot.push_back(std::move(fn.blocks[bi]));
                }
                for (auto& cb : cold) hot.push_back(std::move(cb));
                fn.blocks = std::move(hot);
            }

            // Re-index block IDs
            for (std::size_t bi = 0; bi < fn.blocks.size(); ++bi) {
                fn.blocks[bi].id = BlockId{static_cast<uint32_t>(bi)};
            }

            // 5. Jump-to-next-block elimination (`jmp .next` / `b .next`), which cleans up every
            // materialized fallthrough jump whose target remained the immediate successor!
            for (std::size_t bi = 0; bi + 1 < fn.blocks.size(); ++bi) {
                auto& blk = fn.blocks[bi];
                if (blk.insts.empty()) continue;
                const auto& last = blk.insts.back();
                bool is_uncond = (last.mnemonic == "jmp" || last.mnemonic == "b");
                if (is_uncond && last.ops.size() == 1) {
                    if (auto* lbl = std::get_if<LabelOp>(&last.ops[0]);
                        lbl && lbl->name == fn.blocks[bi + 1].label) {
                        blk.insts.pop_back();
                    }
                }
            }

            CfgBuildPass<Arch>::build_func_cfg(fn);
        }
    }

private:
    bool global_opt_ = false;
};

}  // namespace aw::mir
