#pragma once

#include "core/diag.hpp"
#include "obj/object.hpp"

#include <string>
#include <vector>

namespace aw::obj {

// Emit an ObjectFile into raw ELF64 / Mach-O64 / PE-COFF64 bytes using LLVM MC
// (includes DWARF v5 .debug_info/.debug_abbrev/.debug_line/.eh_frame,
// Win64/WinARM64 SEH .pdata/.xdata, and Mach-O compact unwind).
[[nodiscard]] Result<std::vector<uint8_t>> emit_object_bytes(
    const ObjectFile& obj, DiagEngine& diag);

[[nodiscard]] Result<void> write_object_file(
    const ObjectFile& obj, const std::string& path, DiagEngine& diag);

}  // namespace aw::obj
