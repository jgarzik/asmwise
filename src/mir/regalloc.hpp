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
template <arch::TargetArch Arch>
class NoSpillRegAllocPass {
public:
    [[nodiscard]] std::string_view name() const noexcept { return "regalloc-nospill"; }

    void run(MirModule<Arch>& mod, DiagEngine& diag) {
        for (auto& fn : mod.functions) {
            if (fn.is_extern || fn.vregs.empty()) continue;
            allocate_func(fn, mod.strings.get(), diag);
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

    void allocate_func(MirFunc<Arch>& fn, StringInterner* interner, DiagEngine& diag) {
        const auto& abi = gen::abi_desc(fn.abi);
        const std::size_t nv = fn.vregs.size();

        if (!fn.cfg_valid) {
            CfgBuildPass<Arch>::build_func_cfg(fn, interner);
        }
        const std::size_t nb = fn.blocks.size();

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
        ensure_effects_cache(fn);
        const auto& all_eff = fn.cached_effects;

        uint32_t pos = 0;
        for (std::size_t bi = 0; bi < nb; ++bi) {
            blk_start[bi] = pos;
            for (const auto& inst : fn.blocks[bi].insts) {
                if (all_eff[pos].flow == gen::FlowKind::Call) call_positions.push_back(pos);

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

        // O(V log Calls) binary search on sorted call_positions!
        if (!call_positions.empty()) {
            for (auto& iv : vreg_iv) {
                if (!iv.valid()) continue;
                auto it = std::upper_bound(call_positions.begin(), call_positions.end(), iv.start);
                if (it != call_positions.end() && *it < iv.end) {
                    iv.crosses_call = true;
                }
            }
        }

        auto is_reserved = [&](typename Arch::Reg r) noexcept {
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
        arch::UnitMask callee_pool_mask{};
        caller_pool.reserve(abi.caller_saved_count);
        callee_pool.reserve(abi.callee_saved_count);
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
                callee_pool_mask |= Arch::reg_unit_mask(r);
            }
        }

        std::vector<uint32_t> order(nv);
        for (uint32_t i = 0; i < nv; ++i) order[i] = i;
        std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
            return vreg_iv[a].start < vreg_iv[b].start;
        });

        std::vector<typename Arch::Reg> candidates;
        candidates.reserve(caller_pool.size() + callee_pool.size());

        for (uint32_t vid : order) {
            auto& desc = fn.vregs[vid];
            const auto& iv = vreg_iv[vid];

            candidates.clear();
            if (desc.reg_class == fe::AutoRegClass::CalleeSaved) {
                candidates.insert(candidates.end(), callee_pool.begin(), callee_pool.end());
            } else if (desc.reg_class == fe::AutoRegClass::CallerSaved) {
                candidates.insert(candidates.end(), caller_pool.begin(), caller_pool.end());
            } else if (iv.crosses_call) {
                candidates.insert(candidates.end(), callee_pool.begin(), callee_pool.end());
                candidates.insert(candidates.end(), caller_pool.begin(), caller_pool.end());
            } else {
                candidates.insert(candidates.end(), caller_pool.begin(), caller_pool.end());
                candidates.insert(candidates.end(), callee_pool.begin(), callee_pool.end());
            }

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
                if (iv.crosses_call && desc.reg_class != fe::AutoRegClass::CallerSaved &&
                    !callee_pool_mask.intersects(cm)) {
                    continue;
                }
                if (iv_phys_conflict.intersects(cm)) continue;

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
        // Concrete physical registers replaced VRegOps; invalidate cached InstEffects so verifiers see them!
        fn.effects_valid = false;
    }
};

}  // namespace aw::mir
