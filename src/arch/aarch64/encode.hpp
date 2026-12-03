#pragma once

#include "arch/aarch64/arch.hpp"
#include "core/bits.hpp"
#include "core/diag.hpp"
#include "mir/mir.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace aw::arch::aarch64 {

enum class RelocKind : uint8_t {
    None = 0,
    Call26,        // BL rel26
    Jump26,        // B rel26
    CondBr19,      // B.cc / CBZ / CBNZ rel19
    AdrPrelPgHi21, // ADRP
    AddAbsLo12,    // ADD imm12 pageoff
};

struct EncodedReloc {
    uint32_t offset = 0;
    RelocKind kind = RelocKind::None;
    std::string_view symbol{};
    int64_t addend = 0;
};

struct EncodeOutput {
    SmallBytes<8> bytes;
    SmallArray<EncodedReloc, 2> relocs;
};

[[nodiscard]] Result<EncodeOutput> encode_inst(
    const mir::MirInst<AArch64>& inst,
    DiagEngine& diag,
    std::optional<int64_t> local_disp = std::nullopt);

[[nodiscard]] InstEffects compute_effects(const mir::MirInst<AArch64>& inst);

[[nodiscard]] std::string print_inst(const mir::MirInst<AArch64>& inst);
[[nodiscard]] std::string print_module(const mir::MirModule<AArch64>& mod);

}  // namespace aw::arch::aarch64
