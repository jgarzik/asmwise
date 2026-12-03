#pragma once

#include "abi_tables.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace aw::asm2aw {

enum class Dialect : uint8_t {
    Auto = 0,
    GasAttX86_64,
    GasIntelX86_64,
    GasAArch64,
};

enum class Arch : uint8_t {
    X86_64 = 0,
    AArch64,
};

enum class MemWidth : uint8_t {
    None = 0,
    Byte = 1,
    Word = 2,
    Dword = 4,
    Qword = 8,
};

struct RegOp {
    std::string name;  // normalized lowercase physical register name
};

struct ImmOp {
    int64_t value = 0;
    std::string symbol;  // non-empty if symbolic immediate
    bool has_hash = false;
};

struct LabelOp {
    std::string name;    // target label or symbol (raw before sanitization)
    bool is_local = false;
    bool is_num_fwd = false;
    bool is_num_bwd = false;
    uint32_t num_label = 0;
};

struct MemOp {
    std::string base;
    std::string index;
    uint8_t scale = 1;
    int64_t disp = 0;
    std::string symbol;
    bool rip_rel = false;
    MemWidth width = MemWidth::None;
    bool pre_index = false;
    bool post_index = false;
    int64_t post_imm = 0;
};

struct ShiftOp {
    std::string kind;  // lsl, lsr, asr
    int64_t amount = 0;
};

using AsmOperand = std::variant<RegOp, ImmOp, LabelOp, MemOp, ShiftOp>;

struct AsmInst {
    std::string mnemonic;
    std::vector<AsmOperand> ops;
    std::string raw_line;
    bool supported = true;
    bool normalized = false;
    std::string skip_reason;
};

struct AsmLabel {
    std::string name;
    bool is_numeric = false;
    uint32_t num_id = 0;
};

struct AsmItem {
    std::variant<AsmLabel, AsmInst> kind;
};

struct AsmFunc {
    std::string name;
    bool is_global = false;
    std::vector<AsmItem> items;
};

struct AsmModule {
    Arch arch = Arch::X86_64;
    Dialect detected_dialect = Dialect::GasAttX86_64;
    std::vector<AsmFunc> functions;
    std::vector<std::string> data_symbols;
};

struct TranslateOptions {
    Dialect dialect = Dialect::Auto;
    gen::AbiKind abi = gen::AbiKind::sysv64;
    bool abi_explicit = false;
    bool preserve_comments = true;
    bool strict = false;
    std::string source_name;
};

struct TranslateStats {
    uint64_t lines_read = 0;
    uint64_t functions_emitted = 0;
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
    virtual void parse(std::string_view src, AsmModule& mod, TranslateStats& stats,
                       std::vector<std::string>& warnings) = 0;
};

}  // namespace aw::asm2aw
