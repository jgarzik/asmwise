#pragma once

#include "mir/cfg.hpp"
#include "mir/mir.hpp"

#include <concepts>
#include <queue>
#include <vector>

namespace aw::mir {

template <typename State>
struct DataflowResult {
    std::vector<State> in;
    std::vector<State> out;
};

// Generic forward fixpoint worklist solver over MirFunc<Arch>.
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

    auto reach = compute_reachable(fn);
    std::vector<bool> initialized(n, false);
    std::vector<bool> in_queue(n, false);
    std::queue<uint32_t> q;

    res.in[0] = entry_state;
    initialized[0] = true;
    q.push(0);
    in_queue[0] = true;

    while (!q.empty()) {
        uint32_t u = q.front();
        q.pop();
        in_queue[u] = false;
        if (!reach[u]) continue;

        State new_out = transfer_block(BlockId{u}, res.in[u]);
        res.out[u] = std::move(new_out);

        for (BlockId succ : fn.blocks[u].succs) {
            uint32_t v = succ.raw;
            if (!initialized[v]) {
                res.in[v] = res.out[u];
                initialized[v] = true;
                if (!in_queue[v]) {
                    q.push(v);
                    in_queue[v] = true;
                }
            } else {
                State merged = join_states(res.in[v], res.out[u]);
                if (!(merged == res.in[v])) {
                    res.in[v] = std::move(merged);
                    if (!in_queue[v]) {
                        q.push(v);
                        in_queue[v] = true;
                    }
                }
            }
        }
    }
    return res;
}

}  // namespace aw::mir
