#include "frontend/lexer.hpp"

#include "diag_table.hpp"

#include <array>
#include <format>

namespace aw::fe {

namespace {

// Bit flags for O(1) character classification without branch chains.
enum CharFlag : uint8_t {
    CF_NONE        = 0,
    CF_IDENT_START = 1u << 0,
    CF_IDENT_CONT  = 1u << 1,
    CF_DIGIT       = 1u << 2,
    CF_SPACE       = 1u << 3,
};

consteval std::array<uint8_t, 256> make_char_table() noexcept {
    std::array<uint8_t, 256> t{};
    for (int c = 'a'; c <= 'z'; ++c) t[c] = CF_IDENT_START | CF_IDENT_CONT;
    for (int c = 'A'; c <= 'Z'; ++c) t[c] = CF_IDENT_START | CF_IDENT_CONT;
    t['_'] = CF_IDENT_START | CF_IDENT_CONT;
    for (int c = '0'; c <= '9'; ++c) t[c] = CF_IDENT_CONT | CF_DIGIT;
    t[' '] = CF_SPACE;
    t['\t'] = CF_SPACE;
    t['\r'] = CF_SPACE;
    return t;
}

consteval std::array<int8_t, 256> make_hex_table() noexcept {
    std::array<int8_t, 256> t{};
    for (auto& v : t) v = -1;
    for (int c = '0'; c <= '9'; ++c) t[c] = static_cast<int8_t>(c - '0');
    for (int c = 'a'; c <= 'f'; ++c) t[c] = static_cast<int8_t>(10 + (c - 'a'));
    for (int c = 'A'; c <= 'F'; ++c) t[c] = static_cast<int8_t>(10 + (c - 'A'));
    return t;
}

inline constexpr auto kCharTable = make_char_table();
inline constexpr auto kHexTable = make_hex_table();

inline bool is_ident_start(char c) noexcept {
    return (kCharTable[static_cast<unsigned char>(c)] & CF_IDENT_START) != 0;
}
inline bool is_ident_cont(char c) noexcept {
    return (kCharTable[static_cast<unsigned char>(c)] & CF_IDENT_CONT) != 0;
}
inline int hex_val(char c) noexcept {
    return kHexTable[static_cast<unsigned char>(c)];
}

}  // namespace

Lexer::Lexer(const SourceManager& sm, FileId file, DiagEngine& diag)
    : file_(file), src_(sm.file(file).content()), diag_(diag) {}

Token Lexer::make_tok(TokenKind k, uint32_t start, uint32_t len, uint64_t iv) const noexcept {
    return Token{k, SourceSpan{file_, start, len}, std::string_view{src_.data() + start, len}, iv};
}

void Lexer::skip_spaces_and_comments() {
    const char* data = src_.data();
    const uint32_t n = static_cast<uint32_t>(src_.size());
    uint32_t p = pos_;
    while (p < n) {
        unsigned char uc = static_cast<unsigned char>(data[p]);
        if ((kCharTable[uc] & CF_SPACE) != 0) {
            ++p;
        } else if (uc == ';' || (uc == '/' && p + 1 < n && data[p + 1] == '/')) {
            p += (uc == ';') ? 1u : 2u;
            while (p < n && data[p] != '\n') ++p;
        } else if (uc == '/' && p + 1 < n && data[p + 1] == '*') {
            uint32_t start = p;
            p += 2;
            bool closed = false;
            while (p + 1 < n) {
                if (data[p] == '*' && data[p + 1] == '/') {
                    p += 2;
                    closed = true;
                    break;
                }
                ++p;
            }
            if (!closed) {
                p = n;
                diag_.error(gen::diag_id(gen::DiagCode::E0002), SourceSpan{file_, start, 2},
                            "unterminated block comment");
            }
        } else {
            break;
        }
    }
    pos_ = p;
}

Token Lexer::lex_number() {
    const char* data = src_.data();
    const uint32_t n = static_cast<uint32_t>(src_.size());
    uint32_t start = pos_;
    uint32_t p = pos_;
    uint64_t val = 0;
    int base = 10;

    if (data[p] == '0' && p + 1 < n) {
        char c1 = data[p + 1];
        if (c1 == 'x' || c1 == 'X') { base = 16; p += 2; }
        else if (c1 == 'b' || c1 == 'B') { base = 2; p += 2; }
        else if (c1 == 'o' || c1 == 'O') { base = 8; p += 2; }
    }

    bool has_digits = false;
    bool is_float = false;
    if (base == 10) {
        // Fast decimal path (99% of integer literals)
        while (p < n) {
            char c = data[p];
            if (c >= '0' && c <= '9') {
                has_digits = true;
                val = val * 10u + static_cast<uint64_t>(c - '0');
                ++p;
            } else if (c == '_') {
                ++p;
            } else if (c == '.' && p + 1 < n && data[p + 1] >= '0' && data[p + 1] <= '9') {
                is_float = true;
                ++p;
                while (p < n && ((data[p] >= '0' && data[p] <= '9') || data[p] == '_')) ++p;
                if (p < n && (data[p] == 'e' || data[p] == 'E')) {
                    ++p;
                    if (p < n && (data[p] == '+' || data[p] == '-')) ++p;
                    while (p < n && ((data[p] >= '0' && data[p] <= '9') || data[p] == '_')) ++p;
                }
                break;
            } else {
                break;
            }
        }
    } else {
        while (p < n) {
            char c = data[p];
            if (c == '_') { ++p; continue; }
            int d = hex_val(c);
            if (d < 0 || d >= base) break;
            has_digits = true;
            val = val * static_cast<uint64_t>(base) + static_cast<uint64_t>(d);
            ++p;
        }
    }

    pos_ = p;
    if (!has_digits && base != 10) {
        diag_.error(gen::diag_id(gen::DiagCode::E0003), SourceSpan{file_, start, pos_ - start},
                    "invalid integer literal: expected digits after base prefix");
    }
    return make_tok(is_float ? TokenKind::FloatLit : TokenKind::IntLit, start, pos_ - start, val);
}

Token Lexer::lex_string() {
    const char* data = src_.data();
    const uint32_t n = static_cast<uint32_t>(src_.size());
    uint32_t start = pos_;
    uint32_t p = pos_ + 1;  // opening '"'
    while (p < n && data[p] != '"' && data[p] != '\n') {
        if (data[p] == '\\' && p + 1 < n) ++p;
        ++p;
    }
    if (p >= n || data[p] != '"') {
        pos_ = p;
        diag_.error(gen::diag_id(gen::DiagCode::E0002), SourceSpan{file_, start, pos_ - start},
                    "unterminated string literal");
    } else {
        pos_ = p + 1;
    }
    return make_tok(TokenKind::StringLit, start, pos_ - start);
}

Token Lexer::lex_char() {
    uint32_t start = pos_;
    advance();  // opening '\''
    uint64_t val = 0;
    if (!eof() && peek() == '\\') {
        advance();
        if (!eof()) {
            char esc = advance();
            switch (esc) {
                case 'n': val = '\n'; break;
                case 'r': val = '\r'; break;
                case 't': val = '\t'; break;
                case '0': val = '\0'; break;
                case '\\': val = '\\'; break;
                case '\'': val = '\''; break;
                default: val = static_cast<unsigned char>(esc); break;
            }
        }
    } else if (!eof() && peek() != '\'') {
        val = static_cast<unsigned char>(advance());
    }
    if (eof() || peek() != '\'') {
        diag_.error(gen::diag_id(gen::DiagCode::E0002), SourceSpan{file_, start, pos_ - start},
                    "unterminated character literal");
    } else {
        advance();
    }
    return make_tok(TokenKind::CharLit, start, pos_ - start, val);
}

std::vector<Token> Lexer::tokenize() {
    std::vector<Token> tokens;
    tokens.reserve(src_.size() / 3 + 16);

    const char* data = src_.data();
    const uint32_t n = static_cast<uint32_t>(src_.size());
    const FileId fid = file_;
    uint32_t p = pos_;

    while (true) {
        // Inline fast whitespace skip before falling back to comment skipper
        while (p < n && (kCharTable[static_cast<unsigned char>(data[p])] & CF_SPACE) != 0) {
            ++p;
        }
        if (p < n && (data[p] == ';' || data[p] == '/')) {
            pos_ = p;
            skip_spaces_and_comments();
            p = pos_;
        }
        if (p >= n) break;

        uint32_t start = p;
        char c = data[p];

        if (c == '\n') {
            ++p;
            if (paren_depth_ == 0 && bracket_depth_ == 0) {
                if (!tokens.empty() && tokens.back().kind != TokenKind::Newline) {
                    tokens.emplace_back(TokenKind::Newline, SourceSpan{fid, start, 1},
                                        std::string_view{data + start, 1}, 0u);
                }
            }
            continue;
        }

        uint8_t cf = kCharTable[static_cast<unsigned char>(c)];
        if ((cf & CF_IDENT_START) != 0) {
            ++p;
            while (p < n && (kCharTable[static_cast<unsigned char>(data[p])] & CF_IDENT_CONT) != 0) {
                ++p;
            }
            uint32_t len = p - start;
            std::string_view word{data + start, len};
            tokens.emplace_back(lookup_keyword(word), SourceSpan{fid, start, len}, word, 0u);
            continue;
        }
        if ((cf & CF_DIGIT) != 0) {
            pos_ = p;
            tokens.push_back(lex_number());
            p = pos_;
            continue;
        }
        if (c == '"') {
            pos_ = p;
            tokens.push_back(lex_string());
            p = pos_;
            continue;
        }
        if (c == '\'') {
            pos_ = p;
            tokens.push_back(lex_char());
            p = pos_;
            continue;
        }
        if (c == '.' && p + 1 < n && is_ident_start(data[p + 1])) {
            bool attached_member =
                !tokens.empty() && tokens.back().span.end() == start &&
                (tokens.back().kind == TokenKind::Ident ||
                 tokens.back().kind == TokenKind::RParen ||
                 tokens.back().kind == TokenKind::RBracket);
            if (!attached_member) {
                ++p;
                while (p < n &&
                       (kCharTable[static_cast<unsigned char>(data[p])] & CF_IDENT_CONT) != 0) {
                    ++p;
                }
                uint32_t len = p - start;
                tokens.emplace_back(TokenKind::DotIdent, SourceSpan{fid, start, len},
                                    std::string_view{data + start, len}, 0u);
                continue;
            }
        }

        // Operators and punctuation
        ++p;
        switch (c) {
            case ',': tokens.emplace_back(TokenKind::Comma, SourceSpan{fid, start, 1}, std::string_view{data + start, 1}, 0u); break;
            case '[': ++bracket_depth_; tokens.emplace_back(TokenKind::LBracket, SourceSpan{fid, start, 1}, std::string_view{data + start, 1}, 0u); break;
            case ']':
                if (bracket_depth_ > 0) --bracket_depth_;
                tokens.emplace_back(TokenKind::RBracket, SourceSpan{fid, start, 1}, std::string_view{data + start, 1}, 0u);
                break;
            case ':': tokens.emplace_back(TokenKind::Colon, SourceSpan{fid, start, 1}, std::string_view{data + start, 1}, 0u); break;
            case '{': tokens.emplace_back(TokenKind::LBrace, SourceSpan{fid, start, 1}, std::string_view{data + start, 1}, 0u); break;
            case '}': tokens.emplace_back(TokenKind::RBrace, SourceSpan{fid, start, 1}, std::string_view{data + start, 1}, 0u); break;
            case '(': ++paren_depth_; tokens.emplace_back(TokenKind::LParen, SourceSpan{fid, start, 1}, std::string_view{data + start, 1}, 0u); break;
            case ')':
                if (paren_depth_ > 0) --paren_depth_;
                tokens.emplace_back(TokenKind::RParen, SourceSpan{fid, start, 1}, std::string_view{data + start, 1}, 0u);
                break;
            case '@': tokens.emplace_back(TokenKind::At, SourceSpan{fid, start, 1}, std::string_view{data + start, 1}, 0u); break;
            case '~': tokens.emplace_back(TokenKind::Tilde, SourceSpan{fid, start, 1}, std::string_view{data + start, 1}, 0u); break;
            case '#': tokens.emplace_back(TokenKind::Hash, SourceSpan{fid, start, 1}, std::string_view{data + start, 1}, 0u); break;
            case '*': tokens.emplace_back(TokenKind::Star, SourceSpan{fid, start, 1}, std::string_view{data + start, 1}, 0u); break;
            case '/': tokens.emplace_back(TokenKind::Slash, SourceSpan{fid, start, 1}, std::string_view{data + start, 1}, 0u); break;
            case '%': tokens.emplace_back(TokenKind::Percent, SourceSpan{fid, start, 1}, std::string_view{data + start, 1}, 0u); break;
            default: {
                pos_ = p;
                switch (c) {
                    case '.':
                        if (peek() == '.') {
                            advance();
                            tokens.push_back(make_tok(TokenKind::DotDot, start, 2));
                        } else {
                            tokens.push_back(make_tok(TokenKind::Dot, start, 1));
                        }
                        break;
                    case '+':
                        if (peek() == '=') {
                            advance();
                            tokens.push_back(make_tok(TokenKind::PlusEq, start, 2));
                        } else {
                            tokens.push_back(make_tok(TokenKind::Plus, start, 1));
                        }
                        break;
                    case '-':
                        if (peek() == '>') {
                            advance();
                            tokens.push_back(make_tok(TokenKind::Arrow, start, 2));
                        } else if (peek() == '=') {
                            advance();
                            tokens.push_back(make_tok(TokenKind::MinusEq, start, 2));
                        } else {
                            tokens.push_back(make_tok(TokenKind::Minus, start, 1));
                        }
                        break;
                    case '=':
                        if (peek() == '=') {
                            advance();
                            tokens.push_back(make_tok(TokenKind::EqEq, start, 2));
                        } else if (peek() == '>') {
                            advance();
                            tokens.push_back(make_tok(TokenKind::FatArrow, start, 2));
                        } else {
                            tokens.push_back(make_tok(TokenKind::Eq, start, 1));
                        }
                        break;
                    case '!':
                        if (peek() == '=') {
                            advance();
                            tokens.push_back(make_tok(TokenKind::BangEq, start, 2));
                        } else {
                            tokens.push_back(make_tok(TokenKind::Bang, start, 1));
                        }
                        break;
                    case '&':
                        if (peek() == '&') {
                            advance();
                            tokens.push_back(make_tok(TokenKind::AmpAmp, start, 2));
                        } else if (peek() == '=') {
                            advance();
                            tokens.push_back(make_tok(TokenKind::AmpEq, start, 2));
                        } else {
                            tokens.push_back(make_tok(TokenKind::Amp, start, 1));
                        }
                        break;
                    case '|':
                        if (peek() == '|') {
                            advance();
                            tokens.push_back(make_tok(TokenKind::PipePipe, start, 2));
                        } else if (peek() == '=') {
                            advance();
                            tokens.push_back(make_tok(TokenKind::PipeEq, start, 2));
                        } else {
                            tokens.push_back(make_tok(TokenKind::Pipe, start, 1));
                        }
                        break;
                    case '^':
                        if (peek() == '=') {
                            advance();
                            tokens.push_back(make_tok(TokenKind::CaretEq, start, 2));
                        } else {
                            tokens.push_back(make_tok(TokenKind::Caret, start, 1));
                        }
                        break;
                    case '<':
                        if (peek() == '<') {
                            advance();
                            tokens.push_back(make_tok(TokenKind::Shl, start, 2));
                        } else if (peek() == '=') {
                            advance();
                            if (peek() == 's' && !is_ident_cont(peek(1))) {
                                advance();
                                tokens.push_back(make_tok(TokenKind::LtEqS, start, 3));
                            } else if (peek() == 'u' && !is_ident_cont(peek(1))) {
                                advance();
                                tokens.push_back(make_tok(TokenKind::LtEqU, start, 3));
                            } else {
                                tokens.push_back(make_tok(TokenKind::LtEq, start, 2));
                            }
                        } else if (peek() == 's' && !is_ident_cont(peek(1))) {
                            advance();
                            tokens.push_back(make_tok(TokenKind::LtS, start, 2));
                        } else if (peek() == 'u' && !is_ident_cont(peek(1))) {
                            advance();
                            tokens.push_back(make_tok(TokenKind::LtU, start, 2));
                        } else {
                            tokens.push_back(make_tok(TokenKind::Lt, start, 1));
                        }
                        break;
                    case '>':
                        if (peek() == '>') {
                            advance();
                            tokens.push_back(make_tok(TokenKind::Shr, start, 2));
                        } else if (peek() == '=') {
                            advance();
                            if (peek() == 's' && !is_ident_cont(peek(1))) {
                                advance();
                                tokens.push_back(make_tok(TokenKind::GtEqS, start, 3));
                            } else if (peek() == 'u' && !is_ident_cont(peek(1))) {
                                advance();
                                tokens.push_back(make_tok(TokenKind::GtEqU, start, 3));
                            } else {
                                tokens.push_back(make_tok(TokenKind::GtEq, start, 2));
                            }
                        } else if (peek() == 's' && !is_ident_cont(peek(1))) {
                            advance();
                            tokens.push_back(make_tok(TokenKind::GtS, start, 2));
                        } else if (peek() == 'u' && !is_ident_cont(peek(1))) {
                            advance();
                            tokens.push_back(make_tok(TokenKind::GtU, start, 2));
                        } else {
                            tokens.push_back(make_tok(TokenKind::Gt, start, 1));
                        }
                        break;
                    default:
                        diag_.error(gen::diag_id(gen::DiagCode::E0001), SourceSpan{fid, start, 1},
                                    std::format("unexpected character '{}'", c));
                        break;
                }
                p = pos_;
                break;
            }
        }
    }

    pos_ = p;
    tokens.push_back(make_tok(TokenKind::Eof, pos_, 0));
    return tokens;
}

}  // namespace aw::fe
