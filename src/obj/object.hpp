#pragma once

#include "abi_tables.hpp"
#include "core/source.hpp"
#include "mir/mir.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace aw::obj {

enum class ObjectFormat : uint8_t {
    ELF64,
    MachO64,
    COFF64,
};

enum class RelocType : uint8_t {
    Abs64,
    Abs32,
    X86_PC32,
    Arm64_Call26,
    Arm64_Jump26,
    Arm64_CondBr19,
    Arm64_Adrp21,
    Arm64_AddLo12,
};

struct Relocation {
    uint64_t offset = 0;
    RelocType type = RelocType::Abs64;
    std::string symbol;
    int64_t addend = 0;
};

struct LineRecord {
    uint64_t offset = 0;
    uint32_t file_id = 0;
    uint32_t line = 1;
    uint32_t col = 1;
};

struct CfiRecord {
    uint64_t offset = 0;  // byte offset relative to function start
    mir::CfiOp op{};
};

struct FuncRecord {
    std::string name;
    bool is_global = false;
    uint64_t start_offset = 0;  // offset inside .text
    uint64_t size = 0;
    uint32_t frame_size = 0;
    std::vector<CfiRecord> cfi_ops;
    std::vector<LineRecord> lines;
};

struct DataSymbol {
    std::string name;
    std::string section;  // ".rodata", ".data", ".bss", etc.
    bool is_global = false;
    uint32_t align = 8;
    std::vector<uint8_t> bytes;
    std::vector<Relocation> relocs;
};

struct SourceFileEntry {
    uint32_t id = 0;
    std::string path;
};

struct ObjectFile {
    gen::ArchKind arch = gen::ArchKind::X86_64;
    ObjectFormat format = ObjectFormat::ELF64;
    std::string os = "linux";
    bool emit_debug_unwind = true;

    std::vector<SourceFileEntry> source_files;
    std::vector<std::string> extern_symbols;

    // Code section (.text)
    std::vector<uint8_t> text_bytes;
    std::vector<Relocation> text_relocs;
    std::vector<FuncRecord> functions;

    // Data sections
    std::vector<DataSymbol> data_symbols;
};

}  // namespace aw::obj
