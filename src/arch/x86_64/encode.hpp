#pragma once

#include "arch/x86_64/arch.hpp"
#include "core/bits.hpp"
#include "core/diag.hpp"
#include "mir/mir.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace aw::arch::x86_64 {

enum class RelocKind : uint8_t {
    None = 0,
    PC32,      // RIP-relative data or call/jmp rel32
    Abs64,     // 64-bit absolute symbol address
};

struct EncodedReloc {
    uint32_t offset = 0;
    RelocKind kind = RelocKind::None;
    std::string_view symbol{};
    int64_t addend = 0;
};

struct EncodeOutput {
    SmallBytes<16> bytes;
    SmallArray<EncodedReloc, 2> relocs;
};

// Encode a single MIR instruction using the generated constexpr kIsaTable.
// If `branch_disp` is provided (known local label delta from END of instruction),
// uses short rel8 when `prefer_short` is true and displacement fits.
[[nodiscard]] Result<EncodeOutput> encode_inst(
    const mir::MirInst<X86_64>& inst,
    DiagEngine& diag,
    std::optional<int64_t> local_disp = std::nullopt,
    bool prefer_short = false);

// Compute instruction semantic effects directly from the generated kIsaTable.
[[nodiscard]] InstEffects compute_effects(const mir::MirInst<X86_64>& inst);

// Intel-syntax assembly printer for `--emit-asm`.
[[nodiscard]] std::string print_inst(const mir::MirInst<X86_64>& inst);
[[nodiscard]] std::string print_module(const mir::MirModule<X86_64>& mod);

}  // namespace aw::arch::x86_64
