#include "frontend/lexer.hpp"

#include "diag_table.hpp"

#include <cctype>
#include <format>

namespace aw::fe {

namespace {
constexpr bool is_ident_start(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}
constexpr bool is_ident_cont(char c) noexcept {
    return is_ident_start(c) || (c >= '0' && c <= '9');
}
constexpr int hex_val(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}
}  // namespace

Lexer::Lexer(const SourceManager& sm, FileId file, DiagEngine& diag)
    : file_(file), src_(sm.file(file).content()), diag_(diag) {}

Token Lexer::make_tok(TokenKind k, uint32_t start, uint32_t len, uint64_t iv) const noexcept {
    return Token{k, SourceSpan{file_, start, len}, src_.substr(start, len), iv};
}

void Lexer::skip_spaces_and_comments() {
    while (!eof()) {
        char c = peek();
        if (c == ' ' || c == '\t' || c == '\r') {
            advance();
        } else if (c == ';' || (c == '/' && peek(1) == '/')) {
            while (!eof() && peek() != '\n') advance();
        } else if (c == '/' && peek(1) == '*') {
            uint32_t start = pos_;
            advance();
            advance();
            bool closed = false;
            while (!eof()) {
                if (peek() == '*' && peek(1) == '/') {
                    advance();
                    advance();
                    closed = true;
                    break;
                }
                advance();
            }
            if (!closed) {
                diag_.error(gen::diag_id(gen::DiagCode::E0002), SourceSpan{file_, start, 2},
                            "unterminated block comment");
            }
        } else {
            break;
        }
    }
}

Token Lexer::lex_number() {
    uint32_t start = pos_;
    uint64_t val = 0;
    int base = 10;

    if (peek() == '0' && (peek(1) == 'x' || peek(1) == 'X')) {
        base = 16;
        advance();
        advance();
    } else if (peek() == '0' && (peek(1) == 'b' || peek(1) == 'B')) {
        base = 2;
        advance();
        advance();
    } else if (peek() == '0' && (peek(1) == 'o' || peek(1) == 'O')) {
        base = 8;
        advance();
        advance();
    }

    bool has_digits = false;
    bool is_float = false;
    while (!eof()) {
        char c = peek();
        if (c == '_') {
            advance();
            continue;
        }
        if (base == 10 && c == '.' && peek(1) >= '0' && peek(1) <= '9') {
            is_float = true;
            advance();
            while (!eof() && ((peek() >= '0' && peek() <= '9') || peek() == '_')) advance();
            if (peek() == 'e' || peek() == 'E') {
                advance();
                if (peek() == '+' || peek() == '-') advance();
                while (!eof() && ((peek() >= '0' && peek() <= '9') || peek() == '_')) advance();
            }
            break;
        }
        int d = hex_val(c);
        if (d < 0 || d >= base) break;
        has_digits = true;
        val = val * static_cast<uint64_t>(base) + static_cast<uint64_t>(d);
        advance();
    }

    if (!has_digits && base != 10) {
        diag_.error(gen::diag_id(gen::DiagCode::E0003), SourceSpan{file_, start, pos_ - start},
                    "invalid integer literal: expected digits after base prefix");
    }
    return make_tok(is_float ? TokenKind::FloatLit : TokenKind::IntLit, start, pos_ - start, val);
}

Token Lexer::lex_string() {
    uint32_t start = pos_;
    advance();  // opening '"'
    while (!eof() && peek() != '"' && peek() != '\n') {
        if (peek() == '\\' && pos_ + 1 < src_.size()) advance();
        advance();
    }
    if (eof() || peek() != '"') {
        diag_.error(gen::diag_id(gen::DiagCode::E0002), SourceSpan{file_, start, pos_ - start},
                    "unterminated string literal");
    } else {
        advance();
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

Token Lexer::lex_ident_or_kw() {
    uint32_t start = pos_;
    while (!eof() && is_ident_cont(peek())) advance();
    std::string_view word = src_.substr(start, pos_ - start);
    TokenKind kw = lookup_keyword(word);
    return make_tok(kw, start, pos_ - start);
}

Token Lexer::lex_dot_ident() {
    uint32_t start = pos_;
    advance();  // '.'
    while (!eof() && is_ident_cont(peek())) advance();
    return make_tok(TokenKind::DotIdent, start, pos_ - start);
}

std::vector<Token> Lexer::tokenize() {
    std::vector<Token> tokens;
    tokens.reserve(src_.size() / 4 + 16);

    while (true) {
        skip_spaces_and_comments();
        if (eof()) break;

        uint32_t start = pos_;
        char c = peek();

        if (c == '\n') {
            advance();
            if (paren_depth_ == 0 && bracket_depth_ == 0) {
                if (!tokens.empty() && tokens.back().kind != TokenKind::Newline) {
                    tokens.push_back(make_tok(TokenKind::Newline, start, 1));
                }
            }
            continue;
        }

        if (c >= '0' && c <= '9') {
            tokens.push_back(lex_number());
            continue;
        }
        if (c == '"') {
            tokens.push_back(lex_string());
            continue;
        }
        if (c == '\'') {
            tokens.push_back(lex_char());
            continue;
        }
        if (is_ident_start(c)) {
            tokens.push_back(lex_ident_or_kw());
            continue;
        }
        if (c == '.' && is_ident_start(peek(1))) {
            // Adjacent `.field` (no whitespace after Ident/)/]) vs whitespace-separated `.local_label`.
            bool attached_member =
                !tokens.empty() && tokens.back().span.end() == start &&
                (tokens.back().kind == TokenKind::Ident ||
                 tokens.back().kind == TokenKind::RParen ||
                 tokens.back().kind == TokenKind::RBracket);
            if (!attached_member) {
                tokens.push_back(lex_dot_ident());
                continue;
            }
        }

        // Operators and punctuation
        advance();
        switch (c) {
            case '{': tokens.push_back(make_tok(TokenKind::LBrace, start, 1)); break;
            case '}': tokens.push_back(make_tok(TokenKind::RBrace, start, 1)); break;
            case '(': ++paren_depth_; tokens.push_back(make_tok(TokenKind::LParen, start, 1)); break;
            case ')':
                if (paren_depth_ > 0) --paren_depth_;
                tokens.push_back(make_tok(TokenKind::RParen, start, 1));
                break;
            case '[': ++bracket_depth_; tokens.push_back(make_tok(TokenKind::LBracket, start, 1)); break;
            case ']':
                if (bracket_depth_ > 0) --bracket_depth_;
                tokens.push_back(make_tok(TokenKind::RBracket, start, 1));
                break;
            case ',': tokens.push_back(make_tok(TokenKind::Comma, start, 1)); break;
            case ':': tokens.push_back(make_tok(TokenKind::Colon, start, 1)); break;
            case '@': tokens.push_back(make_tok(TokenKind::At, start, 1)); break;
            case '~': tokens.push_back(make_tok(TokenKind::Tilde, start, 1)); break;
            case '#': tokens.push_back(make_tok(TokenKind::Hash, start, 1)); break;
            case '*': tokens.push_back(make_tok(TokenKind::Star, start, 1)); break;
            case '/': tokens.push_back(make_tok(TokenKind::Slash, start, 1)); break;
            case '%': tokens.push_back(make_tok(TokenKind::Percent, start, 1)); break;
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
                diag_.error(gen::diag_id(gen::DiagCode::E0001), SourceSpan{file_, start, 1},
                            std::format("unexpected character '{}'", c));
                break;
        }
    }

    tokens.push_back(make_tok(TokenKind::Eof, pos_, 0));
    return tokens;
}

}  // namespace aw::fe
