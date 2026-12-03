#pragma once

#include "asm2aw/ir.hpp"
#include "core/intern.hpp"

#include <cstdint>
#include <string>
#include <string_view>

namespace aw::asm2aw {

enum class ExprSyntax : uint8_t {
    Gas = 0,
    Nasm,
    Masm,
    ArmAsm,
};

// Evaluate an integer constant expression using dialect-appropriate numeric literals
// and full operator precedence (wrap-safe unsigned arithmetic, zero UB).
[[nodiscard]] bool eval_const_expr(std::string_view expr, const StringMap<int64_t>& consts,
                                   ExprSyntax syntax, int64_t& out) noexcept;

struct PreprocessResult {
    std::string owned_text;       // populated only when preprocessing transformed the source
    std::string_view text{};      // points to either original `src` (fast path) or `owned_text`
    StringMap<int64_t> consts;    // numeric constants defined via EQU/.equ/.set/%assign/#define/SETA
    uint64_t macros_expanded = 0;
    bool truncated = false;
};

// Run dialect-native preprocessing (C/GAS/NASM/MASM/armasm64 conditionals, constants,
// single-line defines, multi-line macros, and repeat loops).
// Zero-copy fast path when source contains no preprocessor directives and no CLI defines.
[[nodiscard]] PreprocessResult preprocess_source(std::string_view src, Dialect dialect,
                                                 const TranslateOptions& opts);

}  // namespace aw::asm2aw
