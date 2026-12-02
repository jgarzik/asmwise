#pragma once

#include "core/source.hpp"
#include "token_table.hpp"

#include <cstdint>
#include <string_view>

namespace aw::fe {

struct Token {
    TokenKind kind = TokenKind::Eof;
    SourceSpan span{};
    std::string_view text{};
    uint64_t int_val = 0;
};

}  // namespace aw::fe
