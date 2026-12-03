#pragma once

#include "mir/cfg.hpp"
#include "mir/mir.hpp"

#include <concepts>
#include <vector>

namespace aw::mir {

template <typename State>
struct DataflowResult {
    std::vector<State> in;
    std::vector<State> out;
};

// Generic RPO-ordered forward fixpoint worklist solver over MirFunc<Arch>.
// Uses cached `fn.rpo` / `fn.reachable` (zero redundant BFS, zero std::queue/deque allocs)
// and skips successor propagation when block out-state is unchanged.
// `transfer_block(block_id, in_state) -> out_state`
// `join_states(lhs, rhs) -> joined_state` (must be monotone & finite height).
template <arch::TargetArch Arch, typename State, typename TransferFn, typename JoinFn>
[[nodiscard]] DataflowResult<State> solve_forward(
    const MirFunc<Arch>& fn,
    const State& entry_state,
    const State& bottom_state,
    TransferFn&& transfer_block,
    JoinFn&& join_states) {
    const std::size_t n = fn.blocks.size();
    DataflowResult<State> res;
    res.in.assign(n, bottom_state);
    res.out.assign(n, bottom_state);
    if (n == 0) return res;

    if (!fn.cfg_valid || fn.reachable.size() != n) {
        compute_cfg_order(fn);
    }

    std::vector<uint8_t> initialized(n, 0);
    std::vector<uint8_t> out_valid(n, 0);
    std::vector<uint8_t> dirty(n, 0);

    res.in[0] = entry_state;
    initialized[0] = 1;
    dirty[0] = 1;

    bool any_dirty = true;
    while (any_dirty) {
        any_dirty = false;
        for (uint32_t u : fn.rpo) {
            if (!dirty[u]) continue;
            dirty[u] = 0;

            State new_out = transfer_block(BlockId{u}, res.in[u]);
            if (out_valid[u] && new_out == res.out[u]) {
                continue;
            }
            res.out[u] = std::move(new_out);
            out_valid[u] = 1;

            for (BlockId succ : fn.blocks[u].succs) {
                uint32_t v = succ.raw;
                if (!initialized[v]) {
                    res.in[v] = res.out[u];
                    initialized[v] = 1;
                    dirty[v] = 1;
                    any_dirty = true;
                } else {
                    State merged = join_states(res.in[v], res.out[u]);
                    if (!(merged == res.in[v])) {
                        res.in[v] = std::move(merged);
                        dirty[v] = 1;
                        any_dirty = true;
                    }
                }
            }
        }
    }
    return res;
}

}  // namespace aw::mir
