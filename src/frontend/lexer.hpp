#pragma once

#include "core/diag.hpp"
#include "core/source.hpp"
#include "frontend/token.hpp"

#include <vector>

namespace aw::fe {

class Lexer {
public:
    Lexer(const SourceManager& sm, FileId file, DiagEngine& diag);

    [[nodiscard]] std::vector<Token> tokenize();

private:
    [[nodiscard]] bool eof() const noexcept { return pos_ >= src_.size(); }
    [[nodiscard]] char peek(uint32_t ahead = 0) const noexcept {
        return (pos_ + ahead < src_.size()) ? src_[pos_ + ahead] : '\0';
    }
    char advance() noexcept { return src_[pos_++]; }

    void skip_spaces_and_comments();
    Token lex_number();
    Token lex_string();
    Token lex_char();
    Token lex_ident_or_kw();
    Token lex_dot_ident();
    Token make_tok(TokenKind k, uint32_t start, uint32_t len, uint64_t iv = 0) const noexcept;

    FileId file_;
    std::string_view src_;
    DiagEngine& diag_;
    uint32_t pos_ = 0;
    uint32_t paren_depth_ = 0;
    uint32_t bracket_depth_ = 0;
};

}  // namespace aw::fe
