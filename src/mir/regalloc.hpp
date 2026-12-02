#pragma once

#include "abi_tables.hpp"
#include "diag_table.hpp"
#include "mir/cfg.hpp"
#include "mir/mir.hpp"

#include <algorithm>
#include <format>
#include <limits>
#include <vector>

namespace aw::mir {

// Jasmin-inspired no-implicit-spilling symbolic register allocator (`reg x = auto(...)`).
// Fails with E0303 rather than silently introducing stack traffic if registers are exhausted.
// Uses backward CFG liveness for physical registers and extends intervals across loop back-edges
// so an allocated register never clobbers a physical register live across the vreg's lifetime.
template <arch::TargetArch Arch>
class NoSpillRegAllocPass {
public:
    [[nodiscard]] std::string_view name() const noexcept { return "regalloc-nospill"; }

    void run(MirModule<Arch>& mod, DiagEngine& diag) {
        for (auto& fn : mod.functions) {
            if (fn.is_extern || fn.vregs.empty()) continue;
            allocate_func(fn, diag);
        }
    }

private:
    struct Interval {
        uint32_t start = std::numeric_limits<uint32_t>::max();
        uint32_t end = 0;
        bool crosses_call = false;
        [[nodiscard]] bool valid() const noexcept { return start <= end; }
        [[nodiscard]] bool overlaps(const Interval& o) const noexcept {
            return valid() && o.valid() && start <= o.end && o.start <= end;
        }
    };

    void allocate_func(MirFunc<Arch>& fn, DiagEngine& diag) {
        const auto& abi = gen::abi_desc(fn.abi);
        const std::size_t nv = fn.vregs.size();
        const std::size_t nb = fn.blocks.size();

        CfgBuildPass<Arch>::build_func_cfg(fn);

        // Compute return-register live-out mask for `ret` blocks
        arch::UnitMask ret_mask;
        for (uint8_t i = 0; i < abi.int_ret_count; ++i) {
            ret_mask |= Arch::reg_unit_mask(static_cast<typename Arch::Reg>(abi.int_rets[i]));
        }
        for (uint8_t i = 0; i < abi.fp_ret_count; ++i) {
            ret_mask |= Arch::reg_unit_mask(static_cast<typename Arch::Reg>(abi.fp_rets[i]));
        }

        // Linearize instruction positions per block and record vreg def/use bounds
        std::vector<uint32_t> blk_start(nb, 0);
        std::vector<uint32_t> blk_end(nb, 0);
        std::vector<Interval> vreg_iv(nv);
        std::vector<uint32_t> call_positions;
        std::vector<arch::InstEffects> all_eff;

        uint32_t pos = 0;
        for (std::size_t bi = 0; bi < nb; ++bi) {
            blk_start[bi] = pos;
            for (const auto& inst : fn.blocks[bi].insts) {
                auto eff = inst_effects(inst);
                all_eff.push_back(eff);
                if (eff.flow == gen::FlowKind::Call) call_positions.push_back(pos);

                for (const auto& op : inst.ops) {
                    if (auto* vr = std::get_if<VRegOp>(&op)) {
                        auto& iv = vreg_iv[vr->id.raw];
                        iv.start = std::min(iv.start, pos);
                        iv.end = std::max(iv.end, pos);
                    } else if (auto* m = std::get_if<MemOp<Arch>>(&op);
                               m && m->base_vreg.has_value()) {
                        auto& iv = vreg_iv[m->base_vreg->raw];
                        iv.start = std::min(iv.start, pos);
                        iv.end = std::max(iv.end, pos);
                    }
                }
                ++pos;
            }
            blk_end[bi] = pos;
        }
        const uint32_t total_insts = pos;

        // Extend vreg lifetimes across any CFG loop back-edge (bi -> succ where succ <= bi)
        for (std::size_t bi = 0; bi < nb; ++bi) {
            if (blk_end[bi] == blk_start[bi]) continue;
            uint32_t loop_end = blk_end[bi] - 1;
            for (BlockId succ : fn.blocks[bi].succs) {
                if (succ.raw <= bi) {
                    uint32_t loop_start = blk_start[succ.raw];
                    for (auto& iv : vreg_iv) {
                        if (!iv.valid()) continue;
                        // If a vreg is defined before the loop and used inside (or across) it,
                        // it must remain live until the end of the loop body.
                        if (iv.start < loop_start && iv.end >= loop_start && iv.end < loop_end) {
                            iv.end = loop_end;
                        }
                    }
                }
            }
        }

        // Backward CFG dataflow for physical-register liveness (live_in / live_out per block)
        std::vector<arch::UnitMask> block_use(nb);
        std::vector<arch::UnitMask> block_def(nb);
        for (std::size_t bi = 0; bi < nb; ++bi) {
            arch::UnitMask defs;
            arch::UnitMask uses;
            for (uint32_t p = blk_start[bi]; p < blk_end[bi]; ++p) {
                const auto& eff = all_eff[p];
                uses |= (eff.reads & ~defs);
                defs |= (eff.writes | eff.clobbers);
            }
            block_use[bi] = uses;
            block_def[bi] = defs;
        }

        std::vector<arch::UnitMask> live_in(nb);
        std::vector<arch::UnitMask> live_out(nb);
        bool changed = true;
        while (changed) {
            changed = false;
            for (std::size_t bi = nb; bi-- > 0;) {
                arch::UnitMask out;
                if (fn.blocks[bi].succs.empty() && !fn.blocks[bi].insts.empty() &&
                    all_eff[blk_end[bi] - 1].flow == gen::FlowKind::Ret) {
                    out |= ret_mask;
                }
                for (BlockId s : fn.blocks[bi].succs) {
                    out |= live_in[s.raw];
                }
                arch::UnitMask in = block_use[bi] | (out & ~block_def[bi]);
                if (out != live_out[bi] || in != live_in[bi]) {
                    live_out[bi] = out;
                    live_in[bi] = in;
                    changed = true;
                }
            }
        }

        // Compute per-instruction physical-register interference mask:
        // a physical register interferes at position `p` if it is read/written/clobbered at `p`
        // OR live-across `p` (live_before or live_after).
        std::vector<arch::UnitMask> phys_interf(total_insts);
        for (std::size_t bi = 0; bi < nb; ++bi) {
            arch::UnitMask live = live_out[bi];
            for (uint32_t p = blk_end[bi]; p-- > blk_start[bi];) {
                const auto& eff = all_eff[p];
                arch::UnitMask before = (live & ~(eff.writes | eff.clobbers)) | eff.reads;
                phys_interf[p] = live | before | eff.reads | eff.writes | eff.clobbers;
                live = before;
            }
        }

        for (auto& iv : vreg_iv) {
            if (!iv.valid()) continue;
            for (uint32_t cp : call_positions) {
                if (iv.start < cp && cp < iv.end) {
                    iv.crosses_call = true;
                    break;
                }
            }
        }

        // Build candidate GPR pool per ABI (64-bit GPRs only, excluding reserved/SP/FP/LR)
        auto is_reserved = [&](typename Arch::Reg r) {
            if (r == Arch::kStackPtr || r == Arch::kFramePtr) return true;
            if constexpr (std::is_same_v<Arch, arch::AArch64>) {
                if (r == gen::aarch64::Reg::X30 || r == gen::aarch64::Reg::XZR) return true;
            }
            for (uint8_t i = 0; i < abi.reserved_count; ++i) {
                if (static_cast<typename Arch::Reg>(abi.reserved[i]) == r) return true;
            }
            return false;
        };

        std::vector<typename Arch::Reg> caller_pool;
        std::vector<typename Arch::Reg> callee_pool;
        for (uint8_t i = 0; i < abi.caller_saved_count; ++i) {
            auto r = static_cast<typename Arch::Reg>(abi.caller_saved[i]);
            const auto& info = Arch::reg_info(r);
            if (info.bits == 64 && !is_reserved(r) &&
                info.bank == decltype(info.bank)::Gpr) {
                caller_pool.push_back(r);
            }
        }
        for (uint8_t i = 0; i < abi.callee_saved_count; ++i) {
            auto r = static_cast<typename Arch::Reg>(abi.callee_saved[i]);
            const auto& info = Arch::reg_info(r);
            if (info.bits == 64 && !is_reserved(r) &&
                info.bank == decltype(info.bank)::Gpr) {
                callee_pool.push_back(r);
            }
        }

        // Order vregs by start position (linear scan without spilling)
        std::vector<uint32_t> order(nv);
        for (uint32_t i = 0; i < nv; ++i) order[i] = i;
        std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
            return vreg_iv[a].start < vreg_iv[b].start;
        });

        for (uint32_t vid : order) {
            auto& desc = fn.vregs[vid];
            const auto& iv = vreg_iv[vid];

            std::vector<typename Arch::Reg> candidates;
            if (desc.reg_class == fe::AutoRegClass::CalleeSaved) {
                candidates = callee_pool;
            } else if (desc.reg_class == fe::AutoRegClass::CallerSaved) {
                candidates = caller_pool;
            } else {
                // Prefer caller-saved if not crossing a call; callee-saved if crossing a call
                if (iv.crosses_call) {
                    candidates.insert(candidates.end(), callee_pool.begin(), callee_pool.end());
                    candidates.insert(candidates.end(), caller_pool.begin(), caller_pool.end());
                } else {
                    candidates.insert(candidates.end(), caller_pool.begin(), caller_pool.end());
                    candidates.insert(candidates.end(), callee_pool.begin(), callee_pool.end());
                }
            }

            // Union all physical-register interferences across [iv.start, iv.end]
            arch::UnitMask iv_phys_conflict;
            if (iv.valid()) {
                for (uint32_t p = iv.start; p <= iv.end && p < total_insts; ++p) {
                    iv_phys_conflict |= phys_interf[p];
                }
            }

            std::optional<typename Arch::Reg> chosen;
            for (auto cand : candidates) {
                arch::UnitMask cm = Arch::reg_unit_mask(cand);
                if (desc.excluded_units.intersects(cm)) continue;
                if (iv.crosses_call) {
                    bool is_cs = std::find(callee_pool.begin(), callee_pool.end(), cand) !=
                                 callee_pool.end();
                    if (!is_cs && desc.reg_class != fe::AutoRegClass::CallerSaved) continue;
                }
                if (iv_phys_conflict.intersects(cm)) continue;

                // Check interference against already-assigned vregs
                bool conflict = false;
                for (uint32_t other = 0; other < nv; ++other) {
                    if (other == vid || fn.vregs[other].assigned_phys == 0xFFFF) continue;
                    if (iv.overlaps(vreg_iv[other]) &&
                        Arch::reg_unit_mask(
                            static_cast<typename Arch::Reg>(fn.vregs[other].assigned_phys))
                            .intersects(cm)) {
                        conflict = true;
                        break;
                    }
                }
                if (!conflict) {
                    chosen = cand;
                    break;
                }
            }

            if (!chosen.has_value()) {
                diag.error(
                    gen::diag_id(gen::DiagCode::E0303), desc.span,
                    std::format("cannot allocate symbolic register '{}' without spilling in '{}'",
                                desc.name, fn.name),
                    "all permitted GPRs are live or excluded here",
                    "spill a live value explicitly to a 'local' stack slot or narrow a register scope");
                continue;
            }
            desc.assigned_phys = static_cast<uint16_t>(*chosen);
        }

        if (diag.has_errors()) return;

        // Rewrite all VRegOp and MemOp::base_vreg to concrete physical registers!
        for (auto& blk : fn.blocks) {
            for (auto& inst : blk.insts) {
                for (auto& op : inst.ops) {
                    if (auto* vr = std::get_if<VRegOp>(&op)) {
                        auto phys = static_cast<typename Arch::Reg>(fn.vregs[vr->id.raw].assigned_phys);
                        if (vr->bits != 64) {
                            phys = Arch::subreg(phys, vr->bits).value_or(phys);
                        }
                        op = PhysRegOp<Arch>{phys};
                    } else if (auto* m = std::get_if<MemOp<Arch>>(&op); m && m->base_vreg.has_value()) {
                        m->base = static_cast<typename Arch::Reg>(
                            fn.vregs[m->base_vreg->raw].assigned_phys);
                        m->base_vreg.reset();
                    }
                }
            }
        }
    }
};

}  // namespace aw::mir
