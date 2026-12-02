#pragma once

#include "arch/aarch64/encode.hpp"
#include "arch/x86_64/encode.hpp"
#include "mir/mir.hpp"

#include <format>
#include <queue>
#include <string>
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

template <arch::TargetArch Arch>
class CfgBuildPass {
public:
    [[nodiscard]] std::string_view name() const noexcept { return "cfg-build"; }

    void run(MirModule<Arch>& mod, DiagEngine&) {
        for (auto& fn : mod.functions) {
            if (fn.is_extern || fn.blocks.empty()) continue;
            build_func_cfg(fn);
        }
    }

    static void build_func_cfg(MirFunc<Arch>& fn) {
        // Step 1: Split blocks immediately after any control-transfer instruction in mid-block
        // so every block is a true single-entry, single-exit basic block for dataflow analysis.
        std::vector<MirBlock<Arch>> split_blocks;
        split_blocks.reserve(fn.blocks.size());
        uint32_t split_id = 0;

        for (auto& blk : fn.blocks) {
            MirBlock<Arch> cur;
            cur.label = std::move(blk.label);
            cur.is_cold = blk.is_cold;
            for (std::size_t i = 0; i < blk.insts.size(); ++i) {
                auto eff = inst_effects(blk.insts[i]);
                cur.insts.push_back(std::move(blk.insts[i]));
                bool is_term = (eff.flow == gen::FlowKind::BranchCond ||
                                eff.flow == gen::FlowKind::BranchUncond ||
                                eff.flow == gen::FlowKind::Ret ||
                                eff.flow == gen::FlowKind::Trap ||
                                eff.flow == gen::FlowKind::IndirectJump);
                if (is_term && i + 1 < blk.insts.size()) {
                    cur.id = BlockId{static_cast<uint32_t>(split_blocks.size())};
                    split_blocks.push_back(std::move(cur));
                    cur = MirBlock<Arch>{};
                    cur.label = std::format(".__split_{}", ++split_id);
                    cur.is_cold = blk.is_cold;
                }
            }
            cur.id = BlockId{static_cast<uint32_t>(split_blocks.size())};
            split_blocks.push_back(std::move(cur));
        }
        fn.blocks = std::move(split_blocks);

        // Step 2: Connect CFG successor and predecessor edges.
        std::unordered_map<std::string, BlockId> label_map;
        for (auto& b : fn.blocks) {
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

            for (auto& inst : blk.insts) {
                auto eff = inst_effects(inst);
                if (eff.flow == gen::FlowKind::BranchUncond ||
                    eff.flow == gen::FlowKind::BranchCond) {
                    for (auto& op : inst.ops) {
                        if (auto* lbl = std::get_if<LabelOp>(&op)) {
                            if (auto it = label_map.find(lbl->name); it != label_map.end()) {
                                lbl->target = it->second;
                                add_edge(blk.id, it->second);
                            }
                        }
                    }
                    if (eff.flow == gen::FlowKind::BranchUncond) {
                        falls_through = false;
                        break;
                    }
                } else if (eff.flow == gen::FlowKind::Ret ||
                           eff.flow == gen::FlowKind::Trap ||
                           eff.flow == gen::FlowKind::IndirectJump) {
                    falls_through = false;
                    break;
                }
            }

            if (falls_through && bi + 1 < fn.blocks.size()) {
                add_edge(blk.id, BlockId{static_cast<uint32_t>(bi + 1)});
            }
        }
    }
};

template <arch::TargetArch Arch>
[[nodiscard]] std::vector<bool> compute_reachable(const MirFunc<Arch>& fn) {
    std::vector<bool> vis(fn.blocks.size(), false);
    if (fn.blocks.empty()) return vis;
    std::queue<uint32_t> q;
    vis[0] = true;
    q.push(0);
    while (!q.empty()) {
        uint32_t u = q.front();
        q.pop();
        for (BlockId v : fn.blocks[u].succs) {
            if (!vis[v.raw]) {
                vis[v.raw] = true;
                q.push(v.raw);
            }
        }
    }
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
