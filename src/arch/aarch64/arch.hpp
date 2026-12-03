#pragma once

#include "aarch64_isa.hpp"
#include "aarch64_regs.hpp"
#include "arch/concept.hpp"

namespace aw::arch {

struct AArch64 {
    using Reg = gen::aarch64::Reg;
    using RegInfo = gen::aarch64::RegInfo;
    using InstDesc = gen::aarch64::InstDesc;

    static constexpr gen::ArchKind kKind = gen::ArchKind::AArch64;
    static constexpr std::string_view kName = "aarch64";
    static constexpr uint32_t kInstAlign = 4;
    static constexpr Reg kStackPtr = Reg::SP;
    static constexpr Reg kFramePtr = Reg::X29;

    [[nodiscard]] static constexpr std::optional<Reg> parse_reg(std::string_view s) noexcept {
        return gen::aarch64::parse_reg(s);
    }

    [[nodiscard]] static constexpr const RegInfo& reg_info(Reg r) noexcept {
        return gen::aarch64::reg_info(r);
    }

    [[nodiscard]] static constexpr UnitMask reg_unit_mask(Reg r) noexcept {
        return mask_from_words(reg_info(r).unit_mask);
    }

    // Writing a 32-bit W register on AArch64 zero-extends into the 64-bit X parent register.
    [[nodiscard]] static constexpr UnitMask reg_write_mask(Reg r) noexcept {
        const auto& info = reg_info(r);
        if (info.zero_extends_parent) return reg_unit_mask(info.parent);
        return reg_unit_mask(r);
    }

    [[nodiscard]] static constexpr std::optional<Reg> subreg(Reg r, uint16_t bits) noexcept {
        const auto& info = reg_info(r);
        if (info.bank != gen::aarch64::RegBank::Gpr && info.bank != gen::aarch64::RegBank::Sp) {
            return std::nullopt;
        }
        Reg out = Reg::Invalid;
        switch (bits) {
            case 64: out = info.sub64; break;
            case 32: out = info.sub32; break;
            default: return std::nullopt;
        }
        return out == Reg::Invalid ? std::nullopt : std::optional<Reg>{out};
    }

    [[nodiscard]] static constexpr std::span<const InstDesc> lookup_mnemonic(
        std::string_view m) noexcept {
        return gen::aarch64::lookup_mnemonic(m);
    }

    [[nodiscard]] static constexpr bool is_pseudo_op(std::string_view m) noexcept {
        return gen::aarch64::is_pseudo_op(m);
    }
};

static_assert(TargetArch<AArch64>);

}  // namespace aw::arch
