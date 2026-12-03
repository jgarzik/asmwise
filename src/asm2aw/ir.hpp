#pragma once

#include "abi_tables.hpp"
#include "core/bits.hpp"
#include "core/intern.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace aw::asm2aw {

enum class Dialect : uint8_t {
    Auto = 0,
    GasAttX86_64,
    GasIntelX86_64,
    GasAArch64,
    NasmX86_64,
    MasmX86_64,
    ArmAsm64,
};

enum class Arch : uint8_t {
    X86_64 = 0,
    AArch64,
};

enum class TargetOs : uint8_t {
    Unknown = 0,
    Linux,
    MacOS,
    Windows,
};

enum class MemWidth : uint8_t {
    None = 0,
    Byte = 1,
    Word = 2,
    Dword = 4,
    Qword = 8,
};

// Compact, trivially copyable IR operands backed by AsmModule::strings or static ISA literals.
struct RegOp {
    std::string_view name{};
};

struct ImmOp {
    int64_t value = 0;
    std::string_view symbol{};
    bool has_hash = false;
};

struct LabelOp {
    std::string_view name{};
    uint32_t num_label = 0;
    bool is_local = false;
    bool is_num_fwd = false;
    bool is_num_bwd = false;
};

struct MemOp {
    std::string_view base{};
    std::string_view index{};
    std::string_view symbol{};
    int64_t disp = 0;
    int64_t post_imm = 0;
    uint8_t scale = 1;
    MemWidth width = MemWidth::None;
    bool rip_rel = false;
    bool pre_index = false;
    bool post_index = false;
};

struct ShiftOp {
    std::string_view kind{};  // "lsl", "lsr", "asr"
    int64_t amount = 0;
};

using AsmOperand = std::variant<RegOp, ImmOp, LabelOp, MemOp, ShiftOp>;

struct AsmInst {
    std::string_view mnemonic{};
    SmallArray<AsmOperand, 4> ops{};
    std::string_view raw_line{};
    std::string_view skip_reason{};
    bool supported = true;
    bool normalized = false;
};

struct AsmLabel {
    std::string_view name{};
    uint32_t num_id = 0;
    bool is_numeric = false;
};

struct AsmItem {
    std::variant<AsmLabel, AsmInst> kind;
};

static_assert(std::is_trivially_copyable_v<AsmOperand>);
static_assert(std::is_trivially_copyable_v<AsmInst>);
static_assert(std::is_trivially_copyable_v<AsmItem>);

struct AsmFunc {
    std::string_view name{};
    bool is_global = false;
    std::vector<AsmItem> items;
};

struct AsmDataItem {
    std::string_view name{};
    std::string_view section{};  // ".rodata", ".data", ".bss"
    std::vector<uint8_t> bytes;
    uint64_t zero_bytes = 0;     // trailing zero fill (or full .bss size when bytes is empty)
    uint32_t align = 1;
    bool is_global = false;
    bool is_mut = false;
    bool truncated = false;      // true if non-zero data exceeded literal buffer cap (emit { ..zero })
};

struct AsmModule {
    Arch arch = Arch::X86_64;
    Dialect detected_dialect = Dialect::GasAttX86_64;
    TargetOs detected_os = TargetOs::Unknown;
    std::unique_ptr<StringInterner> strings = std::make_unique<StringInterner>();
    std::vector<AsmFunc> functions;
    std::vector<AsmDataItem> data_items;
    std::vector<std::string_view> data_symbols;

    [[nodiscard]] std::string_view intern(std::string_view sv) {
        if (sv.empty()) return {};
        return strings->view(strings->intern(sv));
    }
};

struct TranslateOptions {
    Dialect dialect = Dialect::Auto;
    gen::AbiKind abi = gen::AbiKind::sysv64;
    bool abi_explicit = false;
    bool preserve_comments = true;
    bool strict = false;
    std::string source_name;
    std::vector<std::pair<std::string, std::string>> defines;
    std::vector<std::string> undefines;
    std::vector<std::string> include_dirs;
};

struct TranslateStats {
    uint64_t lines_read = 0;
    uint64_t functions_emitted = 0;
    uint64_t data_items_emitted = 0;
    uint64_t labels_emitted = 0;
    uint64_t insts_translated = 0;
    uint64_t insts_normalized = 0;
    uint64_t insts_skipped = 0;
    uint64_t directives_skipped = 0;
};

struct TranslateResult {
    bool ok = true;
    std::string aw_source;
    TranslateStats stats{};
    std::vector<std::string> warnings;
    std::string error;
};

class DialectParser {
public:
    virtual ~DialectParser() = default;
    virtual void parse(std::string_view src, AsmModule& mod, const TranslateOptions& opts,
                       TranslateStats& stats, std::vector<std::string>& warnings) = 0;
};

}  // namespace aw::asm2aw
