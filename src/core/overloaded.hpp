#pragma once

#include <utility>
#include <variant>

namespace aw {

template <class... Ts>
struct Overloaded : Ts... {
    using Ts::operator()...;
};

template <class... Ts>
Overloaded(Ts...) -> Overloaded<Ts...>;

template <typename Variant, typename... Handlers>
constexpr decltype(auto) match(Variant&& v, Handlers&&... handlers) {
    return std::visit(Overloaded{std::forward<Handlers>(handlers)...},
                      std::forward<Variant>(v));
}

template <typename Fn>
class ScopeExit {
public:
    explicit constexpr ScopeExit(Fn fn) noexcept : fn_(std::move(fn)) {}
    ~ScopeExit() {
        if (active_) fn_();
    }
    ScopeExit(const ScopeExit&) = delete;
    ScopeExit& operator=(const ScopeExit&) = delete;
    void dismiss() noexcept { active_ = false; }

private:
    Fn fn_;
    bool active_ = true;
};

template <typename Fn>
ScopeExit(Fn) -> ScopeExit<Fn>;

}  // namespace aw
