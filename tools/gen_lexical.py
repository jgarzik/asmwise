#!/usr/bin/env python3
"""Generate build/gen/token_table.hpp from spec/lexical.toml (SSoT)."""

from pathlib import Path
import tomllib


def cpp_escape(s: str) -> str:
    return s.replace("\\", "\\\\").replace('"', '\\"')


def generate_lexical(spec_dir: Path, out_dir: Path) -> None:
    lex_path = spec_dir / "lexical.toml"
    data = tomllib.loads(lex_path.read_text(encoding="utf-8"))

    specials = data["special"]
    keywords = data["keyword"]
    operators = data["operator"]

    lines: list[str] = [
        "// GENERATED FILE — DO NOT EDIT. Source: spec/lexical.toml",
        "#pragma once",
        "",
        "#include <array>",
        "#include <cstddef>",
        "#include <cstdint>",
        "#include <string_view>",
        "",
        "namespace aw::fe {",
        "",
        "enum class TokenKind : uint16_t {",
    ]

    for idx, sp in enumerate(specials):
        suffix = " = 0" if idx == 0 else ""
        lines.append(f"    {sp['name']}{suffix},")

    lines.append("    // Keywords (from spec/lexical.toml)")
    for kw in keywords:
        lines.append(f"    {kw['name']},")

    lines.append("    // Punctuation & Operators (from spec/lexical.toml)")
    for op in operators:
        lines.append(f"    {op['name']},")

    lines.extend([
        "};",
        "",
        "struct KeywordEntry {",
        "    std::string_view word;",
        "    TokenKind kind;",
        "};",
        "",
        "// Sorted lexicographically for constexpr binary search.",
        "inline constexpr auto kKeywords = std::to_array<KeywordEntry>({",
    ])

    for kw in sorted(keywords, key=lambda k: k["text"]):
        lines.append(f'    {{"{cpp_escape(kw["text"])}", TokenKind::{kw["name"]}}},')

    lines.extend([
        "});",
        "",
        "[[nodiscard]] constexpr TokenKind lookup_keyword(std::string_view word) noexcept {",
        "    switch (word.size()) {",
    ])

    by_len: dict[int, list[dict]] = {}
    for kw in sorted(keywords, key=lambda k: k["text"]):
        by_len.setdefault(len(kw["text"]), []).append(kw)
    for length in sorted(by_len):
        lines.append(f"        case {length}:")
        by_c0: dict[str, list[dict]] = {}
        for kw in by_len[length]:
            by_c0.setdefault(kw["text"][0], []).append(kw)
        lines.append("            switch (word[0]) {")
        for c0 in sorted(by_c0):
            lines.append(f"                case '{c0}':")
            for kw in by_c0[c0]:
                lines.append(f'                    if (word == "{cpp_escape(kw["text"])}") return TokenKind::{kw["name"]};')
            lines.append("                    return TokenKind::Ident;")
        lines.append("                default: return TokenKind::Ident;")
        lines.append("            }")

    lines.extend([
        "        default: return TokenKind::Ident;",
        "    }",
        "}",
        "",
        "[[nodiscard]] constexpr bool is_keywords_sorted() noexcept {",
        "    for (std::size_t i = 1; i < kKeywords.size(); ++i) {",
        "        if (!(kKeywords[i - 1].word < kKeywords[i].word)) return false;",
        "    }",
        "    return true;",
        "}",
        'static_assert(is_keywords_sorted(), "kKeywords must be strictly sorted");',
        "",
        "// Pratt binary operator precedence generated from spec/lexical.toml (0 = non-binary).",
        "[[nodiscard]] constexpr int token_binary_prec(TokenKind k) noexcept {",
        "    switch (k) {",
    ])

    for op in operators:
        prec = op.get("prec", 0)
        if prec > 0:
            lines.append(f"        case TokenKind::{op['name']}: return {prec};")

    lines.extend([
        "        default: return 0;",
        "    }",
        "}",
        "",
        "[[nodiscard]] constexpr std::string_view token_kind_name(TokenKind k) noexcept {",
        "    switch (k) {",
    ])

    for sp in specials:
        lines.append(f'        case TokenKind::{sp["name"]}: return "{sp["name"]}";')
    for kw in keywords:
        lines.append(f'        case TokenKind::{kw["name"]}: return "{cpp_escape(kw["text"])}";')
    for op in operators:
        lines.append(f'        case TokenKind::{op["name"]}: return "{cpp_escape(op["text"])}";')

    lines.extend([
        "    }",
        '    return "<unknown>";',
        "}",
        "",
        "}  // namespace aw::fe",
        "",
    ])

    out_path = out_dir / "token_table.hpp"
    out_path.write_text("\n".join(lines), encoding="utf-8")
