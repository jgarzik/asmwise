#pragma once

#include "abi_tables.hpp"
#include "core/bits.hpp"
#include "isa_common.hpp"

#include <concepts>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace aw::arch {

using UnitMask = BitSet<256>;
using FlagMask = uint8_t;

struct InstEffects {
    UnitMask reads{};
    UnitMask writes{};
    UnitMask clobbers{};
    FlagMask flags_read = 0;
    FlagMask flags_write = 0;
    FlagMask flags_undef = 0;
    int32_t stack_delta = 0;
    bool stack_dynamic = false;
    gen::FlowKind flow = gen::FlowKind::Fallthrough;
    gen::MemOrder mem_order = gen::MemOrder::None;
    bool lint_partial_reg = false;
};

template <typename A>
concept TargetArch = requires(std::string_view name, typename A::Reg r) {
    typename A::Reg;
    typename A::RegInfo;
    typename A::InstDesc;
    { A::kKind } -> std::convertible_to<gen::ArchKind>;
    { A::kName } -> std::convertible_to<std::string_view>;
    { A::kInstAlign } -> std::convertible_to<uint32_t>;
    { A::parse_reg(name) } -> std::same_as<std::optional<typename A::Reg>>;
    { A::reg_info(r) } -> std::same_as<const typename A::RegInfo&>;
    { A::reg_unit_mask(r) } -> std::same_as<UnitMask>;
    { A::reg_write_mask(r) } -> std::same_as<UnitMask>;
    { A::lookup_mnemonic(name) } -> std::same_as<std::span<const typename A::InstDesc>>;
    { A::is_pseudo_op(name) } -> std::same_as<bool>;
};

[[nodiscard]] constexpr UnitMask mask_from_words(const std::array<uint64_t, 4>& w) noexcept {
    UnitMask m;
    for (std::size_t i = 0; i < 4; ++i) m.set_word(i, w[i]);
    return m;
}

}  // namespace aw::arch
