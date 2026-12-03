#pragma once

#include "arch/concept.hpp"
#include "x86_64_isa.hpp"
#include "x86_64_regs.hpp"

namespace aw::arch {

struct X86_64 {
    using Reg = gen::x86_64::Reg;
    using RegInfo = gen::x86_64::RegInfo;
    using InstDesc = gen::x86_64::InstDesc;

    static constexpr gen::ArchKind kKind = gen::ArchKind::X86_64;
    static constexpr std::string_view kName = "x86_64";
    static constexpr uint32_t kInstAlign = 1;
    static constexpr Reg kStackPtr = Reg::RSP;
    static constexpr Reg kFramePtr = Reg::RBP;

    [[nodiscard]] static constexpr std::optional<Reg> parse_reg(std::string_view s) noexcept {
        return gen::x86_64::parse_reg(s);
    }

    [[nodiscard]] static constexpr const RegInfo& reg_info(Reg r) noexcept {
        return gen::x86_64::reg_info(r);
    }

    [[nodiscard]] static constexpr UnitMask reg_unit_mask(Reg r) noexcept {
        return mask_from_words(reg_info(r).unit_mask);
    }

    // Writing a 32-bit GPR on x86-64 zero-extends into the full 64-bit parent register.
    [[nodiscard]] static constexpr UnitMask reg_write_mask(Reg r) noexcept {
        const auto& info = reg_info(r);
        if (info.zero_extends_parent) return reg_unit_mask(info.parent);
        return reg_unit_mask(r);
    }

    [[nodiscard]] static constexpr std::optional<Reg> subreg(Reg r, uint16_t bits) noexcept {
        const auto& info = reg_info(r);
        if (info.bank != gen::x86_64::RegBank::Gpr) return std::nullopt;
        Reg out = Reg::Invalid;
        switch (bits) {
            case 64: out = info.sub64; break;
            case 32: out = info.sub32; break;
            case 16: out = info.sub16; break;
            case 8:  out = info.sub8;  break;
            default: return std::nullopt;
        }
        return out == Reg::Invalid ? std::nullopt : std::optional<Reg>{out};
    }

    [[nodiscard]] static constexpr std::span<const InstDesc> lookup_mnemonic(
        std::string_view m) noexcept {
        return gen::x86_64::lookup_mnemonic(m);
    }

    [[nodiscard]] static constexpr bool is_pseudo_op(std::string_view m) noexcept {
        return gen::x86_64::is_pseudo_op(m);
    }
};

static_assert(TargetArch<X86_64>);

}  // namespace aw::arch
