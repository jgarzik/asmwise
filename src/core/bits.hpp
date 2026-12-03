#pragma once

#include <array>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace aw {

template <std::size_t Bits>
class BitSet {
public:
    static constexpr std::size_t kBits = Bits;
    static constexpr std::size_t kWords = (Bits + 63) / 64;

    constexpr BitSet() noexcept = default;

    static constexpr BitSet single(std::size_t bit) noexcept {
        BitSet b;
        b.set(bit);
        return b;
    }

    constexpr void set(std::size_t bit) noexcept {
        assert(bit < Bits);
        words_[bit / 64] |= (uint64_t{1} << (bit % 64));
    }

    constexpr void reset(std::size_t bit) noexcept {
        assert(bit < Bits);
        words_[bit / 64] &= ~(uint64_t{1} << (bit % 64));
    }

    [[nodiscard]] constexpr bool test(std::size_t bit) const noexcept {
        assert(bit < Bits);
        return (words_[bit / 64] & (uint64_t{1} << (bit % 64))) != 0;
    }

    [[nodiscard]] constexpr bool any() const noexcept {
        for (uint64_t w : words_) {
            if (w != 0) return true;
        }
        return false;
    }

    [[nodiscard]] constexpr bool none() const noexcept { return !any(); }

    [[nodiscard]] constexpr std::size_t count() const noexcept {
        std::size_t total = 0;
        for (uint64_t w : words_) total += static_cast<std::size_t>(std::popcount(w));
        return total;
    }

    [[nodiscard]] constexpr bool intersects(const BitSet& o) const noexcept {
        for (std::size_t i = 0; i < kWords; ++i) {
            if ((words_[i] & o.words_[i]) != 0) return true;
        }
        return false;
    }

    [[nodiscard]] constexpr bool contains_all(const BitSet& sub) const noexcept {
        for (std::size_t i = 0; i < kWords; ++i) {
            if ((words_[i] & sub.words_[i]) != sub.words_[i]) return false;
        }
        return true;
    }

    template <typename Fn>
    constexpr void for_each_set(Fn&& fn) const {
        for (std::size_t i = 0; i < kWords; ++i) {
            uint64_t w = words_[i];
            while (w != 0) {
                auto tz = static_cast<std::size_t>(std::countr_zero(w));
                fn(i * 64 + tz);
                w &= (w - 1);
            }
        }
    }

    constexpr BitSet& operator|=(const BitSet& o) noexcept {
        for (std::size_t i = 0; i < kWords; ++i) words_[i] |= o.words_[i];
        return *this;
    }
    constexpr BitSet& operator&=(const BitSet& o) noexcept {
        for (std::size_t i = 0; i < kWords; ++i) words_[i] &= o.words_[i];
        return *this;
    }
    constexpr BitSet& operator^=(const BitSet& o) noexcept {
        for (std::size_t i = 0; i < kWords; ++i) words_[i] ^= o.words_[i];
        return *this;
    }

    [[nodiscard]] constexpr BitSet operator|(const BitSet& o) const noexcept {
        BitSet r = *this;
        r |= o;
        return r;
    }
    [[nodiscard]] constexpr BitSet operator&(const BitSet& o) const noexcept {
        BitSet r = *this;
        r &= o;
        return r;
    }
    [[nodiscard]] constexpr BitSet operator^(const BitSet& o) const noexcept {
        BitSet r = *this;
        r ^= o;
        return r;
    }
    [[nodiscard]] constexpr BitSet operator~() const noexcept {
        BitSet r;
        for (std::size_t i = 0; i < kWords; ++i) r.words_[i] = ~words_[i];
        if constexpr ((Bits % 64) != 0) {
            r.words_[kWords - 1] &= (uint64_t{1} << (Bits % 64)) - 1;
        }
        return r;
    }

    [[nodiscard]] constexpr BitSet difference(const BitSet& o) const noexcept {
        return *this & ~o;
    }

    [[nodiscard]] constexpr uint64_t word(std::size_t i) const noexcept { return words_[i]; }
    constexpr void set_word(std::size_t i, uint64_t w) noexcept { words_[i] = w; }

    constexpr bool operator==(const BitSet&) const noexcept = default;

private:
    std::array<uint64_t, kWords> words_{};
};

template <unsigned Bits>
[[nodiscard]] constexpr bool fits_signed(int64_t v) noexcept {
    static_assert(Bits >= 1 && Bits <= 64);
    if constexpr (Bits == 64) return true;
    int64_t min_v = -(int64_t{1} << (Bits - 1));
    int64_t max_v = (int64_t{1} << (Bits - 1)) - 1;
    return v >= min_v && v <= max_v;
}

template <unsigned Bits>
[[nodiscard]] constexpr bool fits_unsigned(uint64_t v) noexcept {
    static_assert(Bits >= 1 && Bits <= 64);
    if constexpr (Bits == 64) return true;
    return v < (uint64_t{1} << Bits);
}

template <unsigned Bits>
[[nodiscard]] constexpr int64_t sign_extend(uint64_t v) noexcept {
    static_assert(Bits >= 1 && Bits <= 64);
    if constexpr (Bits == 64) return static_cast<int64_t>(v);
    uint64_t shift = 64 - Bits;
    return static_cast<int64_t>(v << shift) >> shift;
}

class ByteBuf {
public:
    void emit_u8(uint8_t v) { buf_.push_back(v); }

    void emit_u16_le(uint16_t v) {
        std::size_t n = buf_.size();
        buf_.resize(n + 2);
        buf_[n] = static_cast<uint8_t>(v & 0xFFu);
        buf_[n + 1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    }

    void emit_u32_le(uint32_t v) {
        std::size_t n = buf_.size();
        buf_.resize(n + 4);
        buf_[n] = static_cast<uint8_t>(v & 0xFFu);
        buf_[n + 1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
        buf_[n + 2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
        buf_[n + 3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
    }

    void emit_u64_le(uint64_t v) {
        std::size_t n = buf_.size();
        buf_.resize(n + 8);
        for (std::size_t i = 0; i < 8; ++i) {
            buf_[n + i] = static_cast<uint8_t>((v >> (i * 8)) & 0xFFu);
        }
    }

    void emit_bytes(std::span<const uint8_t> data) {
        buf_.insert(buf_.end(), data.begin(), data.end());
    }

    void emit_str(std::string_view sv) {
        const auto* p = reinterpret_cast<const uint8_t*>(sv.data());
        buf_.insert(buf_.end(), p, p + sv.size());
    }

    void emit_cstr(std::string_view sv) {
        emit_str(sv);
        buf_.push_back(0);
    }

    void emit_zeros(std::size_t n) { buf_.insert(buf_.end(), n, 0); }

    void align_to(std::size_t align, uint8_t pad = 0) {
        if (align <= 1) return;
        std::size_t rem = buf_.size() % align;
        if (rem != 0) buf_.insert(buf_.end(), align - rem, pad);
    }

    void patch_u16_le(std::size_t offset, uint16_t v) {
        assert(offset + 2 <= buf_.size());
        buf_[offset] = static_cast<uint8_t>(v & 0xFF);
        buf_[offset + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
    }

    void patch_u32_le(std::size_t offset, uint32_t v) {
        assert(offset + 4 <= buf_.size());
        buf_[offset] = static_cast<uint8_t>(v & 0xFF);
        buf_[offset + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
        buf_[offset + 2] = static_cast<uint8_t>((v >> 16) & 0xFF);
        buf_[offset + 3] = static_cast<uint8_t>((v >> 24) & 0xFF);
    }

    void patch_u64_le(std::size_t offset, uint64_t v) {
        patch_u32_le(offset, static_cast<uint32_t>(v & 0xFFFFFFFFULL));
        patch_u32_le(offset + 4, static_cast<uint32_t>(v >> 32));
    }

    void emit_uleb128(uint64_t v) {
        do {
            uint8_t byte = static_cast<uint8_t>(v & 0x7FU);
            v >>= 7;
            if (v != 0) byte |= 0x80U;
            buf_.push_back(byte);
        } while (v != 0);
    }

    void emit_sleb128(int64_t v) {
        bool more = true;
        while (more) {
            uint8_t byte = static_cast<uint8_t>(v & 0x7F);
            v >>= 7;
            bool sign_bit = (byte & 0x40) != 0;
            if ((v == 0 && !sign_bit) || (v == -1 && sign_bit)) {
                more = false;
            } else {
                byte |= 0x80U;
            }
            buf_.push_back(byte);
        }
    }

    [[nodiscard]] std::size_t size() const noexcept { return buf_.size(); }
    [[nodiscard]] bool empty() const noexcept { return buf_.empty(); }
    [[nodiscard]] std::span<const uint8_t> bytes() const noexcept { return buf_; }
    [[nodiscard]] std::vector<uint8_t>& vec() noexcept { return buf_; }
    [[nodiscard]] const std::vector<uint8_t>& vec() const noexcept { return buf_; }
    void clear() noexcept { buf_.clear(); }

private:
    std::vector<uint8_t> buf_;
};

// Zero-allocation fixed-capacity byte buffer (e.g., 16 bytes for x86-64 instructions).
template <std::size_t Cap>
class SmallBytes {
    static_assert(Cap <= 255, "SmallBytes capacity must fit in uint8_t");
public:
    static constexpr std::size_t kCapacity = Cap;
    constexpr void emit_u8(uint8_t v) noexcept {
        assert(std::size_t{len_} < Cap);
        data_[len_++] = v;
    }

    constexpr void emit_u16_le(uint16_t v) noexcept {
        assert(std::size_t{len_} + 2u <= Cap);
        data_[len_++] = static_cast<uint8_t>(v & 0xFFu);
        data_[len_++] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    }

    constexpr void emit_u32_le(uint32_t v) noexcept {
        assert(std::size_t{len_} + 4u <= Cap);
        data_[len_++] = static_cast<uint8_t>(v & 0xFFu);
        data_[len_++] = static_cast<uint8_t>((v >> 8) & 0xFFu);
        data_[len_++] = static_cast<uint8_t>((v >> 16) & 0xFFu);
        data_[len_++] = static_cast<uint8_t>((v >> 24) & 0xFFu);
    }

    constexpr void emit_u64_le(uint64_t v) noexcept {
        assert(std::size_t{len_} + 8u <= Cap);
        for (std::size_t i = 0; i < 8; ++i) {
            data_[len_++] = static_cast<uint8_t>((v >> (i * 8)) & 0xFFu);
        }
    }

    constexpr void emit_bytes(std::span<const uint8_t> s) noexcept {
        assert(std::size_t{len_} + s.size() <= Cap);
        for (uint8_t b : s) data_[len_++] = b;
    }

    [[nodiscard]] constexpr const uint8_t* data() const noexcept { return data_.data(); }
    [[nodiscard]] constexpr uint8_t* data() noexcept { return data_.data(); }
    [[nodiscard]] constexpr std::size_t size() const noexcept { return len_; }
    [[nodiscard]] constexpr bool empty() const noexcept { return len_ == 0; }
    [[nodiscard]] constexpr const uint8_t* begin() const noexcept { return data_.data(); }
    [[nodiscard]] constexpr const uint8_t* end() const noexcept { return data_.data() + len_; }
    [[nodiscard]] constexpr uint8_t operator[](std::size_t i) const noexcept {
        assert(i < len_);
        return data_[i];
    }
    [[nodiscard]] constexpr std::span<const uint8_t> bytes() const noexcept { return {data_.data(), len_}; }
    constexpr operator std::span<const uint8_t>() const noexcept { return {data_.data(), len_}; }

private:
    std::array<uint8_t, Cap> data_{};
    uint8_t len_ = 0;
};

// Zero-allocation fixed-capacity small array (e.g., per-instruction relocations).
template <typename T, std::size_t Cap>
class SmallArray {
    static_assert(Cap <= 255, "SmallArray capacity must fit in uint8_t");
public:
    static constexpr std::size_t kCapacity = Cap;

    constexpr void push_back(const T& v) noexcept(std::is_nothrow_copy_assignable_v<T>) {
        assert(std::size_t{len_} < Cap);
        data_[len_++] = v;
    }
    constexpr void push_back(T&& v) noexcept(std::is_nothrow_move_assignable_v<T>) {
        assert(std::size_t{len_} < Cap);
        data_[len_++] = std::move(v);
    }
    constexpr void clear() noexcept { len_ = 0; }

    [[nodiscard]] constexpr std::size_t size() const noexcept { return len_; }
    [[nodiscard]] constexpr bool empty() const noexcept { return len_ == 0; }
    [[nodiscard]] constexpr T* begin() noexcept { return data_.data(); }
    [[nodiscard]] constexpr T* end() noexcept { return data_.data() + len_; }
    [[nodiscard]] constexpr const T* begin() const noexcept { return data_.data(); }
    [[nodiscard]] constexpr const T* end() const noexcept { return data_.data() + len_; }
    [[nodiscard]] constexpr T& operator[](std::size_t i) noexcept {
        assert(i < len_);
        return data_[i];
    }
    [[nodiscard]] constexpr const T& operator[](std::size_t i) const noexcept {
        assert(i < len_);
        return data_[i];
    }

private:
    std::array<T, Cap> data_{};
    uint8_t len_ = 0;
};

}  // namespace aw
