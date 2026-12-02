#pragma once

#include "core/diag.hpp"
#include "mir/mir.hpp"

#include <concepts>
#include <string_view>

namespace aw::mir {

template <typename P, typename Arch>
concept MirPass = arch::TargetArch<Arch> &&
                  requires(P& pass, MirModule<Arch>& mod, DiagEngine& diag) {
                      { pass.name() } -> std::convertible_to<std::string_view>;
                      { pass.run(mod, diag) } -> std::same_as<void>;
                  };

template <arch::TargetArch Arch, MirPass<Arch>... Passes>
void run_pipeline(MirModule<Arch>& mod, DiagEngine& diag, Passes&... passes) {
    (passes.run(mod, diag), ...);
}

}  // namespace aw::mir
