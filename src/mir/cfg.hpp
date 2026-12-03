#pragma once

#include "arch/aarch64/encode.hpp"
#include "arch/x86_64/encode.hpp"
#include "mir/mir.hpp"

#include <algorithm>
#include <format>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace aw::mir {

template <arch::TargetArch Arch>
[[nodiscard]] arch::InstEffects inst_effects(const MirInst<Arch>& inst) {
    if constexpr (std::is_same_v<Arch, arch::X86_64>) {
        return arch::x86_64::compute_effects(inst);
    } else {
        return arch::aarch64::compute_effects(inst);
    }
}

// Fast O(1) FlowKind query without computing full read/write/clobber UnitMasks.
template <arch::TargetArch Arch>
[[nodiscard]] inline gen::FlowKind inst_flow(const MirInst<Arch>& inst) noexcept {
    if constexpr (std::is_same_v<Arch, arch::X86_64>) {
        if (inst.mnemonic == "jmp") {
            if (!inst.ops.empty() && std::holds_alternative<LabelOp>(inst.ops[0])) {
                return gen::FlowKind::BranchUncond;
            }
            return gen::FlowKind::IndirectJump;
        }
    }
    auto cands = Arch::lookup_mnemonic(inst.mnemonic);
    return cands.empty() ? gen::FlowKind::Fallthrough : cands[0].flow;
}

// Compute reachable bitmask and Reverse Post-Order (RPO) once per CFG via iterative DFS.
template <arch::TargetArch Arch>
void compute_cfg_order(const MirFunc<Arch>& fn) {
    const std::size_t n = fn.blocks.size();
    fn.reachable.assign(n, 0);
    fn.rpo.clear();
    if (n == 0) return;

    fn.rpo.reserve(n);
    // Iterative DFS for post-order (avoids recursion stack overflow on deep CFGs)
    struct Frame { uint32_t u; uint32_t edge_idx; };
    std::vector<Frame> stack;
    stack.reserve(std::min<std::size_t>(n, 64));

    fn.reachable[0] = 1;
    stack.push_back(Frame{0, 0});

    while (!stack.empty()) {
        auto& f = stack.back();
        const auto& succs = fn.blocks[f.u].succs;
        if (f.edge_idx < succs.size()) {
            uint32_t v = succs[f.edge_idx++].raw;
            if (v < n && !fn.reachable[v]) {
                fn.reachable[v] = 1;
                stack.push_back(Frame{v, 0});
            }
        } else {
            fn.rpo.push_back(f.u);
            stack.pop_back();
        }
    }
    std::reverse(fn.rpo.begin(), fn.rpo.end());
}

// Lazily compute per-instruction InstEffects cache ONCE per function.
template <arch::TargetArch Arch>
void ensure_effects_cache(const MirFunc<Arch>& fn) {
    if (fn.effects_valid) return;
    const std::size_t nb = fn.blocks.size();
    fn.block_inst_base.resize(nb);
    uint32_t total = 0;
    for (std::size_t bi = 0; bi < nb; ++bi) {
        fn.block_inst_base[bi] = total;
        total += static_cast<uint32_t>(fn.blocks[bi].insts.size());
    }
    fn.cached_effects.resize(total);
    uint32_t pos = 0;
    for (std::size_t bi = 0; bi < nb; ++bi) {
        for (const auto& inst : fn.blocks[bi].insts) {
            fn.cached_effects[pos++] = inst_effects(inst);
        }
    }
    fn.effects_valid = true;
}

template <arch::TargetArch Arch>
class CfgBuildPass {
public:
    [[nodiscard]] std::string_view name() const noexcept { return "cfg-build"; }

    void run(MirModule<Arch>& mod, DiagEngine&) {
        for (auto& fn : mod.functions) {
            if (fn.is_extern || fn.blocks.empty()) continue;
            build_func_cfg(fn, mod.strings.get());
        }
    }

    static void build_func_cfg(MirFunc<Arch>& fn, StringInterner* interner = nullptr) {
        // Step 1: Check whether any block has a mid-block terminator needing splitting.
        auto is_term_flow = [](gen::FlowKind f) noexcept -> bool {
            return f == gen::FlowKind::BranchCond ||
                   f == gen::FlowKind::BranchUncond ||
                   f == gen::FlowKind::Ret ||
                   f == gen::FlowKind::Trap ||
                   f == gen::FlowKind::IndirectJump;
        };

        bool needs_split = false;
        for (const auto& blk : fn.blocks) {
            if (blk.insts.size() <= 1) continue;
            for (std::size_t i = 0; i + 1 < blk.insts.size(); ++i) {
                if (is_term_flow(inst_flow(blk.insts[i]))) {
                    needs_split = true;
                    break;
                }
            }
            if (needs_split) break;
        }

        if (needs_split) {
            std::vector<MirBlock<Arch>> split_blocks;
            split_blocks.reserve(fn.blocks.size() * 2);
            uint32_t split_id = 0;

            for (auto& blk : fn.blocks) {
                MirBlock<Arch> cur;
                cur.label = blk.label;
                cur.is_cold = blk.is_cold;
                cur.insts.reserve(blk.insts.size());
                for (std::size_t i = 0; i < blk.insts.size(); ++i) {
                    bool is_term = is_term_flow(inst_flow(blk.insts[i]));
                    cur.insts.push_back(blk.insts[i]);
                    if (is_term && i + 1 < blk.insts.size()) {
                        cur.id = BlockId{static_cast<uint32_t>(split_blocks.size())};
                        split_blocks.push_back(std::move(cur));
                        cur = MirBlock<Arch>{};
                        if (interner) {
                            std::string s = std::format(".__split_{}", ++split_id);
                            cur.label = interner->view(interner->intern(s));
                        }
                        cur.is_cold = blk.is_cold;
                    }
                }
                cur.id = BlockId{static_cast<uint32_t>(split_blocks.size())};
                split_blocks.push_back(std::move(cur));
            }
            fn.blocks = std::move(split_blocks);
        }

        // Step 2: Connect CFG successor and predecessor edges (using string_view map, zero string copies!).
        std::unordered_map<std::string_view, BlockId> label_map;
        label_map.reserve(fn.blocks.size());
        for (std::size_t bi = 0; bi < fn.blocks.size(); ++bi) {
            auto& b = fn.blocks[bi];
            b.id = BlockId{static_cast<uint32_t>(bi)};
            b.succs.clear();
            b.preds.clear();
            if (!b.label.empty()) label_map[b.label] = b.id;
        }

        auto add_edge = [&](BlockId from, BlockId to) {
            if (!to.is_valid()) return;
            auto& s = fn.blocks[from.raw].succs;
            if (std::find(s.begin(), s.end(), to) == s.end()) s.push_back(to);
            auto& p = fn.blocks[to.raw].preds;
            if (std::find(p.begin(), p.end(), from) == p.end()) p.push_back(from);
        };

        for (std::size_t bi = 0; bi < fn.blocks.size(); ++bi) {
            auto& blk = fn.blocks[bi];
            bool falls_through = true;

            if (!blk.insts.empty()) {
                // After Step 1 splitting, only the LAST instruction can be a terminator!
                auto& inst = blk.insts.back();
                auto flow = inst_flow(inst);
                if (flow == gen::FlowKind::BranchUncond ||
                    flow == gen::FlowKind::BranchCond) {
                    for (auto& op : inst.ops) {
                        if (auto* lbl = std::get_if<LabelOp>(&op)) {
                            if (auto it = label_map.find(lbl->name); it != label_map.end()) {
                                lbl->target = it->second;
                                add_edge(blk.id, it->second);
                            }
                        }
                    }
                    if (flow == gen::FlowKind::BranchUncond) {
                        falls_through = false;
                    }
                } else if (flow == gen::FlowKind::Ret ||
                           flow == gen::FlowKind::Trap ||
                           flow == gen::FlowKind::IndirectJump) {
                    falls_through = false;
                }
            }

            if (falls_through && bi + 1 < fn.blocks.size()) {
                add_edge(blk.id, BlockId{static_cast<uint32_t>(bi + 1)});
            }
        }

        compute_cfg_order(fn);
        fn.cfg_valid = true;
        fn.effects_valid = false;
    }
};

template <arch::TargetArch Arch>
[[nodiscard]] const std::vector<uint8_t>& get_reachable(const MirFunc<Arch>& fn) {
    if (!fn.cfg_valid || fn.reachable.size() != fn.blocks.size()) {
        compute_cfg_order(fn);
    }
    return fn.reachable;
}

template <arch::TargetArch Arch>
[[nodiscard]] std::vector<bool> compute_reachable(const MirFunc<Arch>& fn) {
    const auto& r = get_reachable(fn);
    std::vector<bool> vis(r.size(), false);
    for (std::size_t i = 0; i < r.size(); ++i) vis[i] = (r[i] != 0);
    return vis;
}

template <arch::TargetArch Arch>
[[nodiscard]] std::string dump_cfg(const MirModule<Arch>& mod) {
    std::string out;
    for (const auto& fn : mod.functions) {
        if (fn.is_extern) continue;
        out += std::format("CFG fn {}:\n", fn.name);
        for (const auto& b : fn.blocks) {
            out += std::format("  B{} ({}) -> [", b.id.raw, b.label);
            for (std::size_t i = 0; i < b.succs.size(); ++i) {
                if (i > 0) out += ", ";
                out += std::format("B{}", b.succs[i].raw);
            }
            out += "]\n";
        }
    }
    return out;
}

}  // namespace aw::mir
