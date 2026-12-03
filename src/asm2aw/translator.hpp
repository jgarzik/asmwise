#pragma once

#include "asm2aw/ir.hpp"
#include "core/intern.hpp"

#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace aw::asm2aw {

[[nodiscard]] Dialect detect_dialect(std::string_view src) noexcept;
[[nodiscard]] std::string_view dialect_name(Dialect d) noexcept;
[[nodiscard]] bool parse_dialect_name(std::string_view s, Dialect& out) noexcept;

// Pluggable dialect parser factories
[[nodiscard]] std::unique_ptr<DialectParser> make_gas_x86_64_parser(bool intel_default);
[[nodiscard]] std::unique_ptr<DialectParser> make_gas_aarch64_parser();
[[nodiscard]] std::unique_ptr<DialectParser> make_nasm_x86_64_parser();
[[nodiscard]] std::unique_ptr<DialectParser> make_masm_x86_64_parser();
[[nodiscard]] std::unique_ptr<DialectParser> make_armasm64_parser();

// Shared identifier / helper utilities used by dialect parsers and emitter
[[nodiscard]] std::string sanitize_ident(std::string_view raw);
[[nodiscard]] std::string sanitize_local_label(std::string_view raw);
[[nodiscard]] bool parse_int_literal(std::string_view s, int64_t& out) noexcept;
[[nodiscard]] bool parse_u32_strict(std::string_view s, uint32_t& out) noexcept;
[[nodiscard]] bool is_valid_asm_symbol(std::string_view s) noexcept;
[[nodiscard]] std::string to_lower_ascii(std::string_view s);
[[nodiscard]] std::string_view trim_ws(std::string_view s) noexcept;
void append_i64(std::string& dst, int64_t v);
void append_u64(std::string& dst, uint64_t v);
void append_le_uint(std::vector<uint8_t>& out, uint64_t val, std::size_t width_bytes);
constexpr std::size_t kMaxDataLiteralBytes = 65536;
constexpr uint64_t kMaxDataTotalBytes = 1024ull * 1024ull * 1024ull;  // 1 GiB cap against overflow/DoS
void append_data_zeros(AsmDataItem& di, uint64_t count) noexcept;
[[nodiscard]] bool flush_data_zeros(AsmDataItem& di);
void append_data_bytes(AsmDataItem& di, std::span<const uint8_t> data);
void append_data_le_uint(AsmDataItem& di, uint64_t val, std::size_t width_bytes);
bool parse_quoted_bytes(std::string_view lit, std::vector<uint8_t>& out);
bool handle_gas_data_directive(std::string_view dir_lower, std::string_view arg,
                               std::size_t cur_data_idx, AsmModule& mod,
                               const StringMap<int64_t>& consts);

// Translate one or more assembly source buffers into valid asmwise (.aw) source text.
[[nodiscard]] TranslateResult translate(std::string_view src, const TranslateOptions& opts = {});
[[nodiscard]] TranslateResult translate_files(std::span<const std::string_view> sources,
                                              const TranslateOptions& opts = {});

}  // namespace aw::asm2aw
