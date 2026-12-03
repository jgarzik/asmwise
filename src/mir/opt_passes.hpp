#pragma once

#include "mir/cfg.hpp"
#include "mir/mir.hpp"

#include <algorithm>
#include <format>
#include <vector>

namespace aw::mir {

// Opt-in safe optimizer passes (enabled ONLY via `-O1` / `--optimize`, `fn ... optimize`,
// or scoped `optimize { ... }` blocks — default mode leaves programmer instructions untouched!).
template <arch::TargetArch Arch>
class OptInOptimizerPass {
public:
    explicit OptInOptimizerPass(bool global_opt) : global_opt_(global_opt) {}

    [[nodiscard]] std::string_view name() const noexcept { return "opt-in-passes"; }

    void run(MirModule<Arch>& mod, DiagEngine&) {
        for (auto& fn : mod.functions) {
            if (fn.is_extern || fn.blocks.empty()) continue;
            bool fn_opt = global_opt_ || fn.optimize;
            // O(1) skip when neither global -O1, fn optimize, nor scoped `optimize {}` is active!
            if (!fn_opt && !fn.has_optimize_blocks) continue;

            if (!fn.cfg_valid) {
                CfgBuildPass<Arch>::build_func_cfg(fn, mod.strings.get());
            }
            ensure_effects_cache(fn);

            const std::size_t nb = fn.blocks.size();
            std::vector<uint8_t> blk_flag_use(nb, 0);
            std::vector<uint8_t> blk_flag_def(nb, 0);
            for (std::size_t bi = 0; bi < nb; ++bi) {
                uint8_t defs = 0;
                uint8_t uses = 0;
                const auto& insts = fn.blocks[bi].insts;
                for (std::size_t ii = 0; ii < insts.size(); ++ii) {
                    const auto& eff = fn.effect(bi, ii);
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

            // 1 & 2. Peephole + Encoding Shortening (in-place compaction, zero unnecessary copies!)
            bool any_inst_mutated = false;
            std::vector<uint8_t> flags_live_after;
            for (std::size_t bi = 0; bi < nb; ++bi) {
                auto& blk = fn.blocks[bi];
                const std::size_t ni = blk.insts.size();
                flags_live_after.resize(ni);
                uint8_t flive = flag_live_out[bi];
                for (std::size_t ii = ni; ii-- > 0;) {
                    flags_live_after[ii] = flive;
                    const auto& eff = fn.effect(bi, ii);
                    flive = static_cast<uint8_t>(
                        (flive & ~(eff.flags_write | eff.flags_undef)) | eff.flags_read);
                }

                std::size_t write_idx = 0;
                bool flags_bound = false;
                for (std::size_t ii = 0; ii < ni; ++ii) {
                    auto& inst = blk.insts[ii];
                    if (inst.flag_out_id != kNoId) flags_bound = true;
                    if (inst.flag_in_id != kNoId) flags_bound = false;

                    bool opt_here = (fn_opt || inst.in_optimize) && !inst.is_raw_asm;
                    if (opt_here && inst.mnemonic == "mov" && inst.ops.size() == 2) {
                        auto* d = std::get_if<PhysRegOp<Arch>>(&inst.ops[0]);
                        auto* s = std::get_if<PhysRegOp<Arch>>(&inst.ops[1]);
                        if (d && s && d->reg == s->reg) {
                            any_inst_mutated = true;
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
                                        inst.mnemonic = "xor";
                                        inst.ops = {PhysRegOp<Arch>{*r32}, PhysRegOp<Arch>{*r32}};
                                        any_inst_mutated = true;
                                    } else if (im->value > 0 && im->value <= 0x7FFFFFFFLL) {
                                        inst.ops[0] = PhysRegOp<Arch>{*r32};
                                        any_inst_mutated = true;
                                    }
                                }
                            }
                        }
                    }
                    if (write_idx != ii) {
                        blk.insts[write_idx] = blk.insts[ii];
                    }
                    ++write_idx;
                }
                if (write_idx != ni) {
                    blk.insts.resize(write_idx);
                }
            }
            if (any_inst_mutated) {
                fn.effects_valid = false;
            }

            if (!fn_opt) continue;

            // 3. Dead unreachable block elimination (DCE)
            // CFG topology didn't change during peephole (only mov/xor edits), reuse cached reachability!
            const auto& reach = get_reachable(fn);
            bool has_dead = false;
            bool has_cold = false;
            for (std::size_t bi = 0; bi < fn.blocks.size(); ++bi) {
                if (!reach[bi]) has_dead = true;
                if (bi > 0 && fn.blocks[bi].is_cold) has_cold = true;
            }

            if (has_dead || has_cold) {
                for (std::size_t bi = 0; bi + 1 < fn.blocks.size(); ++bi) {
                    if (!reach[bi] || !reach[bi + 1]) continue;
                    auto& blk = fn.blocks[bi];
                    bool falls_through = true;
                    if (!blk.insts.empty()) {
                        auto flow = inst_flow(blk.insts.back());
                        if (flow == gen::FlowKind::BranchUncond ||
                            flow == gen::FlowKind::IndirectJump ||
                            flow == gen::FlowKind::Ret ||
                            flow == gen::FlowKind::Trap) {
                            falls_through = false;
                        }
                    }
                    if (falls_through) {
                        if (fn.blocks[bi + 1].label.empty()) {
                            fn.blocks[bi + 1].label =
                                mod.intern_str(std::format(".__ft_{}", bi + 1));
                        }
                        MirInst<Arch> jmp;
                        jmp.mnemonic = std::is_same_v<Arch, arch::X86_64> ? "jmp" : "b";
                        jmp.ops = {LabelOp{fn.blocks[bi + 1].label, BlockId::invalid()}};
                        jmp.span = blk.insts.empty() ? fn.span : blk.insts.back().span;
                        blk.insts.push_back(jmp);
                    }
                }

                if (has_dead) {
                    std::vector<MirBlock<Arch>> live_blocks;
                    live_blocks.reserve(fn.blocks.size());
                    for (std::size_t bi = 0; bi < fn.blocks.size(); ++bi) {
                        if (reach[bi]) live_blocks.push_back(std::move(fn.blocks[bi]));
                    }
                    fn.blocks = std::move(live_blocks);
                }

                // 4. Hot/Cold block layout (keep entry at index 0, sink `is_cold` blocks to tail)
                if (has_cold && fn.blocks.size() > 2) {
                    std::vector<MirBlock<Arch>> hot, cold;
                    hot.reserve(fn.blocks.size());
                    hot.push_back(std::move(fn.blocks[0]));
                    for (std::size_t bi = 1; bi < fn.blocks.size(); ++bi) {
                        if (fn.blocks[bi].is_cold) cold.push_back(std::move(fn.blocks[bi]));
                        else hot.push_back(std::move(fn.blocks[bi]));
                    }
                    for (auto& cb : cold) hot.push_back(std::move(cb));
                    fn.blocks = std::move(hot);
                }

                for (std::size_t bi = 0; bi < fn.blocks.size(); ++bi) {
                    fn.blocks[bi].id = BlockId{static_cast<uint32_t>(bi)};
                }
            }

            // 5. Jump-to-next-block elimination (`jmp .next` / `b .next`)
            bool removed_jmp = false;
            for (std::size_t bi = 0; bi + 1 < fn.blocks.size(); ++bi) {
                auto& blk = fn.blocks[bi];
                if (blk.insts.empty()) continue;
                const auto& last = blk.insts.back();
                bool is_uncond = (last.mnemonic == "jmp" || last.mnemonic == "b");
                if (is_uncond && last.ops.size() == 1) {
                    if (auto* lbl = std::get_if<LabelOp>(&last.ops[0]);
                        lbl && lbl->name == fn.blocks[bi + 1].label) {
                        blk.insts.pop_back();
                        removed_jmp = true;
                    }
                }
            }

            if (has_dead || has_cold || removed_jmp) {
                CfgBuildPass<Arch>::build_func_cfg(fn, mod.strings.get());
            }
        }
    }

private:
    bool global_opt_ = false;
};

}  // namespace aw::mir
