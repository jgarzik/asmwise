#pragma once

#include <cassert>
#include <type_traits>
#include <utility>
#include <variant>

namespace aw {

template <typename E>
struct Unexpected {
    E value;

    constexpr explicit Unexpected(E e) noexcept(std::is_nothrow_move_constructible_v<E>)
        : value(std::move(e)) {}
};

template <typename E>
constexpr Unexpected<std::decay_t<E>> unexpected(E&& e) {
    return Unexpected<std::decay_t<E>>{std::forward<E>(e)};
}

template <typename T, typename E>
class Expected {
public:
    using value_type = T;
    using error_type = E;

    constexpr Expected(T val) noexcept(std::is_nothrow_move_constructible_v<T>)
        : storage_(std::in_place_index<0>, std::move(val)) {}

    constexpr Expected(Unexpected<E> err) noexcept(std::is_nothrow_move_constructible_v<E>)
        : storage_(std::in_place_index<1>, std::move(err.value)) {}

    [[nodiscard]] constexpr bool has_value() const noexcept { return storage_.index() == 0; }
    [[nodiscard]] constexpr explicit operator bool() const noexcept { return has_value(); }

    [[nodiscard]] constexpr T& value() & noexcept {
        assert(has_value());
        return std::get<0>(storage_);
    }
    [[nodiscard]] constexpr const T& value() const& noexcept {
        assert(has_value());
        return std::get<0>(storage_);
    }
    [[nodiscard]] constexpr T&& value() && noexcept {
        assert(has_value());
        return std::get<0>(std::move(storage_));
    }

    [[nodiscard]] constexpr T& operator*() & noexcept { return value(); }
    [[nodiscard]] constexpr const T& operator*() const& noexcept { return value(); }
    [[nodiscard]] constexpr T&& operator*() && noexcept { return std::move(*this).value(); }
    [[nodiscard]] constexpr T* operator->() noexcept { return &value(); }
    [[nodiscard]] constexpr const T* operator->() const noexcept { return &value(); }

    [[nodiscard]] constexpr E& error() & noexcept {
        assert(!has_value());
        return std::get<1>(storage_);
    }
    [[nodiscard]] constexpr const E& error() const& noexcept {
        assert(!has_value());
        return std::get<1>(storage_);
    }

    template <typename Fn>
    constexpr auto and_then(Fn&& fn) const& {
        using Ret = std::invoke_result_t<Fn, const T&>;
        if (has_value()) return std::forward<Fn>(fn)(value());
        return Ret(Unexpected<E>{error()});
    }

    template <typename Fn>
    constexpr auto transform(Fn&& fn) const& {
        using U = std::remove_cvref_t<std::invoke_result_t<Fn, const T&>>;
        if (has_value()) return Expected<U, E>(std::forward<Fn>(fn)(value()));
        return Expected<U, E>(Unexpected<E>{error()});
    }

    template <typename U>
    [[nodiscard]] constexpr T value_or(U&& fallback) const& {
        return has_value() ? value() : static_cast<T>(std::forward<U>(fallback));
    }

private:
    std::variant<T, E> storage_;
};

template <typename E>
class Expected<void, E> {
public:
    using value_type = void;
    using error_type = E;

    constexpr Expected() noexcept : storage_(std::in_place_index<0>, std::monostate{}) {}
    constexpr Expected(Unexpected<E> err) noexcept(std::is_nothrow_move_constructible_v<E>)
        : storage_(std::in_place_index<1>, std::move(err.value)) {}

    [[nodiscard]] constexpr bool has_value() const noexcept { return storage_.index() == 0; }
    [[nodiscard]] constexpr explicit operator bool() const noexcept { return has_value(); }

    [[nodiscard]] constexpr E& error() & noexcept {
        assert(!has_value());
        return std::get<1>(storage_);
    }
    [[nodiscard]] constexpr const E& error() const& noexcept {
        assert(!has_value());
        return std::get<1>(storage_);
    }

private:
    std::variant<std::monostate, E> storage_;
};

}  // namespace aw
