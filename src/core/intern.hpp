#pragma once

#include "core/handles.hpp"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace aw {

// Transparent FNV-1a / std::hash string_view hash & equality for zero-allocation lookups
// in std::unordered_map<std::string, V, TransparentStringHash, TransparentStringEqual>.
struct TransparentStringHash {
    using is_transparent = void;
    [[nodiscard]] std::size_t operator()(std::string_view sv) const noexcept {
        return std::hash<std::string_view>{}(sv);
    }
    [[nodiscard]] std::size_t operator()(const std::string& s) const noexcept {
        return std::hash<std::string_view>{}(s);
    }
    [[nodiscard]] std::size_t operator()(const char* s) const noexcept {
        return std::hash<std::string_view>{}(std::string_view{s});
    }
};

struct TransparentStringEqual {
    using is_transparent = void;
    [[nodiscard]] bool operator()(std::string_view a, std::string_view b) const noexcept {
        return a == b;
    }
};

template <typename V>
using StringMap = std::unordered_map<std::string, V, TransparentStringHash, TransparentStringEqual>;

using StringSet = std::unordered_set<std::string, TransparentStringHash, TransparentStringEqual>;

struct SymStrTag {};
using SymStr = Id<SymStrTag>;

// Chunked bump-allocated string interner with flat open-addressing hash table.
// Guarantees pointer-stable, null-terminated std::string_view storage with zero
// per-string heap allocations.
class StringInterner {
public:
    StringInterner() = default;

    SymStr intern(std::string_view sv) {
        uint64_t h = hash_sv(sv);
        if (!slots_.empty()) {
            std::size_t mask = slots_.size() - 1;
            std::size_t idx = static_cast<std::size_t>(h) & mask;
            while (slots_[idx] != kEmpty) {
                uint32_t id = slots_[idx];
                if (hashes_[id] == h && views_[id] == sv) {
                    return SymStr{id};
                }
                idx = (idx + 1) & mask;
            }
        }

        if (slots_.empty()) grow(256);
        else if ((views_.size() + 1) * 10 >= slots_.size() * 7) grow(slots_.size() * 2);

        std::size_t mask = slots_.size() - 1;
        std::size_t idx = static_cast<std::size_t>(h) & mask;
        while (slots_[idx] != kEmpty) {
            idx = (idx + 1) & mask;
        }

        char* dst = alloc_bytes(sv.size() + 1);
        if (!sv.empty()) std::memcpy(dst, sv.data(), sv.size());
        dst[sv.size()] = '\0';
        std::string_view view{dst, sv.size()};

        uint32_t id = static_cast<uint32_t>(views_.size());
        views_.push_back(view);
        hashes_.push_back(h);
        slots_[idx] = id;
        return SymStr{id};
    }

    [[nodiscard]] SymStr lookup(std::string_view sv) const noexcept {
        if (slots_.empty()) return SymStr::invalid();
        uint64_t h = hash_sv(sv);
        std::size_t mask = slots_.size() - 1;
        std::size_t idx = static_cast<std::size_t>(h) & mask;
        while (slots_[idx] != kEmpty) {
            uint32_t id = slots_[idx];
            if (hashes_[id] == h && views_[id] == sv) {
                return SymStr{id};
            }
            idx = (idx + 1) & mask;
        }
        return SymStr::invalid();
    }

    [[nodiscard]] std::string_view view(SymStr id) const noexcept {
        assert(id.is_valid() && id.raw < views_.size());
        return views_[id.raw];
    }

    [[nodiscard]] uint32_t size() const noexcept {
        return static_cast<uint32_t>(views_.size());
    }

private:
    static constexpr uint32_t kEmpty = 0xFFFFFFFFu;
    static constexpr std::size_t kChunkSize = 64 * 1024;

    static uint64_t hash_sv(std::string_view sv) noexcept {
        // FNV-1a 64-bit
        uint64_t h = 14695981039346656037ULL;
        for (unsigned char c : sv) {
            h ^= c;
            h *= 1099511628211ULL;
        }
        return h;
    }

    char* alloc_bytes(std::size_t n) {
        if (chunks_.empty() || chunk_pos_ + n > chunk_cap_) {
            std::size_t cap = std::max(kChunkSize, n);
            chunks_.push_back(std::make_unique<char[]>(cap));
            chunk_pos_ = 0;
            chunk_cap_ = cap;
        }
        char* p = chunks_.back().get() + chunk_pos_;
        chunk_pos_ += n;
        return p;
    }

    void grow(std::size_t new_cap) {
        slots_.assign(new_cap, kEmpty);
        std::size_t mask = new_cap - 1;
        for (uint32_t id = 0; id < static_cast<uint32_t>(views_.size()); ++id) {
            std::size_t idx = static_cast<std::size_t>(hashes_[id]) & mask;
            while (slots_[idx] != kEmpty) idx = (idx + 1) & mask;
            slots_[idx] = id;
        }
    }

    std::vector<std::unique_ptr<char[]>> chunks_;
    std::size_t chunk_pos_ = 0;
    std::size_t chunk_cap_ = 0;
    std::vector<std::string_view> views_;
    std::vector<uint64_t> hashes_;
    std::vector<uint32_t> slots_;
};

}  // namespace aw
