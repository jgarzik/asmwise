#pragma once

#include "core/source.hpp"

#include <array>
#include <cstdint>
#include <string_view>

namespace aw::fe {

enum class TokenKind : uint16_t {
    Eof = 0,
    Newline,
    Ident,
    DotIdent,  // .label
    IntLit,
    FloatLit,
    StringLit,
    CharLit,

    // Keywords
    KwImport,
    KwPub,
    KwExtern,
    KwFn,
    KwStruct,
    KwUnion,
    KwEnum,
    KwBitstruct,
    KwLayout,
    KwConst,
    KwStatic,
    KwMut,
    KwStaticAssert,
    KwReg,
    KwAuto,
    KwLocal,
    KwScope,
    KwIf,
    KwElse,
    KwWhile,
    KwLoop,
    KwBreak,
    KwContinue,
    KwMatch,
    KwReturn,
    KwCall,
    KwIgnoreResult,
    KwContext,
    KwHandler,
    KwIn,
    KwMacro,
    KwComptime,
    KwFor,
    KwPinned,
    KwInput,
    KwScratch,
    KwExit,
    KwAbi,
    KwFrame,
    KwFails,
    KwMustCheck,
    KwClobbers,
    KwUnchecked,
    KwRawAsm,
    KwOptimize,
    KwGuarded,
    KwAcquires,
    KwReleases,
    KwRequiresLock,
    KwLikely,
    KwUnlikely,
    KwSizeof,
    KwAlignof,
    KwOffsetof,
    KwFields,
    KwNull,
    KwTrue,
    KwFalse,
    KwSection,
    KwAlign,

    // Punctuation & Operators
    LBrace,      // {
    RBrace,      // }
    LParen,      // (
    RParen,      // )
    LBracket,    // [
    RBracket,    // ]
    Comma,       // ,
    Colon,       // :
    Semi,        // ; (only if needed; ';' starts asm comment, so Semi reserved)
    Dot,         // .
    DotDot,      // ..
    At,          // @
    Arrow,       // ->
    FatArrow,    // =>
    Plus,        // +
    Minus,       // -
    Star,        // *
    Slash,       // /
    Percent,     // %
    Amp,         // &
    Pipe,        // |
    Caret,       // ^
    Tilde,       // ~
    Bang,        // !
    Hash,        // #
    Eq,          // =
    EqEq,        // ==
    BangEq,      // !=
    Lt,          // <
    LtEq,        // <=
    Gt,          // >
    GtEq,        // >=
    LtS,         // <s
    LtEqS,       // <=s
    GtS,         // >s
    GtEqS,       // >=s
    LtU,         // <u
    LtEqU,       // <=u
    GtU,         // >u
    GtEqU,       // >=u
    AmpAmp,      // &&
    PipePipe,    // ||
    Shl,         // <<
    Shr,         // >>
    PlusEq,      // +=
    MinusEq,     // -=
    AmpEq,       // &=
    PipeEq,      // |=
    CaretEq,     // ^=
};

struct Token {
    TokenKind kind = TokenKind::Eof;
    SourceSpan span{};
    std::string_view text{};
    uint64_t int_val = 0;
};

struct KeywordEntry {
    std::string_view word;
    TokenKind kind;
};

// Sorted lexicographically for constexpr binary search.
inline constexpr auto kKeywords = std::to_array<KeywordEntry>({
    {"abi", TokenKind::KwAbi},
    {"acquires", TokenKind::KwAcquires},
    {"align", TokenKind::KwAlign},
    {"alignof", TokenKind::KwAlignof},
    {"auto", TokenKind::KwAuto},
    {"bitstruct", TokenKind::KwBitstruct},
    {"break", TokenKind::KwBreak},
    {"call", TokenKind::KwCall},
    {"clobbers", TokenKind::KwClobbers},
    {"comptime", TokenKind::KwComptime},
    {"const", TokenKind::KwConst},
    {"context", TokenKind::KwContext},
    {"continue", TokenKind::KwContinue},
    {"else", TokenKind::KwElse},
    {"enum", TokenKind::KwEnum},
    {"exit", TokenKind::KwExit},
    {"extern", TokenKind::KwExtern},
    {"fails", TokenKind::KwFails},
    {"false", TokenKind::KwFalse},
    {"fields", TokenKind::KwFields},
    {"fn", TokenKind::KwFn},
    {"for", TokenKind::KwFor},
    {"frame", TokenKind::KwFrame},
    {"guarded", TokenKind::KwGuarded},
    {"handler", TokenKind::KwHandler},
    {"if", TokenKind::KwIf},
    {"ignore_result", TokenKind::KwIgnoreResult},
    {"import", TokenKind::KwImport},
    {"in", TokenKind::KwIn},
    {"input", TokenKind::KwInput},
    {"layout", TokenKind::KwLayout},
    {"likely", TokenKind::KwLikely},
    {"local", TokenKind::KwLocal},
    {"loop", TokenKind::KwLoop},
    {"macro", TokenKind::KwMacro},
    {"match", TokenKind::KwMatch},
    {"must_check", TokenKind::KwMustCheck},
    {"mut", TokenKind::KwMut},
    {"null", TokenKind::KwNull},
    {"offsetof", TokenKind::KwOffsetof},
    {"optimize", TokenKind::KwOptimize},
    {"pinned", TokenKind::KwPinned},
    {"pub", TokenKind::KwPub},
    {"raw_asm", TokenKind::KwRawAsm},
    {"reg", TokenKind::KwReg},
    {"releases", TokenKind::KwReleases},
    {"requires_lock", TokenKind::KwRequiresLock},
    {"return", TokenKind::KwReturn},
    {"scope", TokenKind::KwScope},
    {"scratch", TokenKind::KwScratch},
    {"section", TokenKind::KwSection},
    {"sizeof", TokenKind::KwSizeof},
    {"static", TokenKind::KwStatic},
    {"static_assert", TokenKind::KwStaticAssert},
    {"struct", TokenKind::KwStruct},
    {"true", TokenKind::KwTrue},
    {"unchecked", TokenKind::KwUnchecked},
    {"union", TokenKind::KwUnion},
    {"unlikely", TokenKind::KwUnlikely},
    {"while", TokenKind::KwWhile},
});

[[nodiscard]] constexpr TokenKind lookup_keyword(std::string_view word) noexcept {
    std::size_t lo = 0, hi = kKeywords.size();
    while (lo < hi) {
        std::size_t mid = lo + (hi - lo) / 2;
        if (kKeywords[mid].word == word) return kKeywords[mid].kind;
        if (kKeywords[mid].word < word) lo = mid + 1;
        else hi = mid;
    }
    return TokenKind::Ident;
}

[[nodiscard]] constexpr bool is_keywords_sorted() noexcept {
    for (std::size_t i = 1; i < kKeywords.size(); ++i) {
        if (!(kKeywords[i - 1].word < kKeywords[i].word)) return false;
    }
    return true;
}
static_assert(is_keywords_sorted(), "kKeywords must be strictly sorted");

}  // namespace aw::fe
