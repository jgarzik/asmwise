#pragma once

#include <algorithm>
#include <cassert>
#include <compare>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <span>
#include <type_traits>
#include <utility>
#include <vector>

namespace aw {

template <typename Tag>
struct Id {
    using tag_type = Tag;
    uint32_t raw = kInvalid;

    static constexpr uint32_t kInvalid = std::numeric_limits<uint32_t>::max();

    constexpr Id() noexcept = default;
    explicit constexpr Id(uint32_t v) noexcept : raw(v) {}

    [[nodiscard]] static constexpr Id invalid() noexcept { return Id{kInvalid}; }
    [[nodiscard]] constexpr bool is_valid() const noexcept { return raw != kInvalid; }
    [[nodiscard]] constexpr explicit operator bool() const noexcept { return is_valid(); }

    constexpr auto operator<=>(const Id&) const noexcept = default;
};

template <typename IdType>
struct IdRange {
    uint32_t start = 0;
    uint32_t count = 0;

    [[nodiscard]] constexpr bool empty() const noexcept { return count == 0; }
    [[nodiscard]] constexpr uint32_t size() const noexcept { return count; }

    struct Iterator {
        uint32_t cur;
        constexpr IdType operator*() const noexcept { return IdType{cur}; }
        constexpr Iterator& operator++() noexcept { ++cur; return *this; }
        constexpr bool operator==(const Iterator& o) const noexcept { return cur == o.cur; }
    };

    [[nodiscard]] constexpr Iterator begin() const noexcept { return Iterator{start}; }
    [[nodiscard]] constexpr Iterator end() const noexcept { return Iterator{start + count}; }
};

template <typename T, typename IdType>
class Arena {
public:
    using value_type = T;
    using id_type = IdType;

    template <typename... Args>
    IdType emplace(Args&&... args) {
        uint32_t idx = static_cast<uint32_t>(items_.size());
        items_.emplace_back(std::forward<Args>(args)...);
        return IdType{idx};
    }

    IdType push(T value) {
        uint32_t idx = static_cast<uint32_t>(items_.size());
        items_.push_back(std::move(value));
        return IdType{idx};
    }

    IdRange<IdType> push_range(std::span<const T> vals) {
        uint32_t start = static_cast<uint32_t>(items_.size());
        if (!vals.empty()) {
            if (items_.size() + vals.size() > items_.capacity()) {
                items_.reserve(std::max(items_.capacity() * 2, items_.size() + vals.size()));
            }
            for (const auto& v : vals) items_.push_back(v);
        }
        return IdRange<IdType>{start, static_cast<uint32_t>(vals.size())};
    }

    [[nodiscard]] T& operator[](IdType id) noexcept {
        assert(id.is_valid() && id.raw < items_.size());
        return items_[id.raw];
    }

    [[nodiscard]] const T& operator[](IdType id) const noexcept {
        assert(id.is_valid() && id.raw < items_.size());
        return items_[id.raw];
    }

    [[nodiscard]] std::span<T> slice(IdRange<IdType> r) noexcept {
        assert(r.start + r.count <= items_.size());
        return std::span<T>{items_.data() + r.start, r.count};
    }

    [[nodiscard]] std::span<const T> slice(IdRange<IdType> r) const noexcept {
        assert(r.start + r.count <= items_.size());
        return std::span<const T>{items_.data() + r.start, r.count};
    }

    [[nodiscard]] std::span<T> span() noexcept { return items_; }
    [[nodiscard]] std::span<const T> span() const noexcept { return items_; }
    [[nodiscard]] uint32_t size() const noexcept { return static_cast<uint32_t>(items_.size()); }
    [[nodiscard]] bool empty() const noexcept { return items_.empty(); }
    void reserve(uint32_t n) { items_.reserve(n); }
    void clear() noexcept { items_.clear(); }

private:
    std::vector<T> items_;
};

// Flat secondary index pool for variable-length lists of IDs stored contiguously.
template <typename Elem>
class ListPool {
public:
    struct Slice {
        uint32_t start = 0;
        uint32_t count = 0;
        [[nodiscard]] constexpr bool empty() const noexcept { return count == 0; }
        [[nodiscard]] constexpr uint32_t size() const noexcept { return count; }
    };

    Slice add(std::span<const Elem> elems) {
        uint32_t s = static_cast<uint32_t>(data_.size());
        if (!elems.empty()) {
            if (data_.size() + elems.size() > data_.capacity()) {
                data_.reserve(std::max(data_.capacity() * 2, data_.size() + elems.size()));
            }
            for (const auto& e : elems) data_.push_back(e);
        }
        return Slice{s, static_cast<uint32_t>(elems.size())};
    }

    [[nodiscard]] std::span<const Elem> get(Slice s) const noexcept {
        assert(s.start + s.count <= data_.size());
        return std::span<const Elem>{data_.data() + s.start, s.count};
    }

    [[nodiscard]] std::span<Elem> get(Slice s) noexcept {
        assert(s.start + s.count <= data_.size());
        return std::span<Elem>{data_.data() + s.start, s.count};
    }

    void reserve(std::size_t n) { data_.reserve(n); }
    void clear() noexcept { data_.clear(); }

private:
    std::vector<Elem> data_;
};

}  // namespace aw

template <typename Tag>
struct std::hash<aw::Id<Tag>> {
    std::size_t operator()(aw::Id<Tag> id) const noexcept {
        return std::hash<uint32_t>{}(id.raw);
    }
};
