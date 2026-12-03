#pragma once

#include "core/diag.hpp"
#include "frontend/ast.hpp"
#include "frontend/token.hpp"

#include <span>

namespace aw::fe {

class Parser {
public:
    Parser(std::span<const Token> tokens, AstContext& ast, DiagEngine& diag);

    void parse_file(std::vector<DeclId>& out_decls);

private:
    [[nodiscard]] const Token& cur() const noexcept { return tokens_[pos_]; }
    [[nodiscard]] const Token& peek(uint32_t ahead = 1) const noexcept {
        uint32_t i = pos_ + ahead;
        return i < tokens_.size() ? tokens_[i] : tokens_.back();
    }
    [[nodiscard]] bool check(TokenKind k) const noexcept { return cur().kind == k; }
    [[nodiscard]] bool at_eof() const noexcept { return cur().kind == TokenKind::Eof; }
    const Token& advance() noexcept {
        const Token& t = tokens_[pos_];
        if (pos_ + 1 < tokens_.size()) ++pos_;
        return t;
    }
    bool match_tok(TokenKind k) noexcept {
        if (check(k)) { advance(); return true; }
        return false;
    }
    void skip_newlines() noexcept {
        while (check(TokenKind::Newline)) advance();
    }
    bool expect(TokenKind k, std::string_view what);
    void sync_to_newline_or_rbrace() noexcept;

    // Declarations
    DeclId parse_decl();
    DeclId parse_import();
    DeclId parse_const(bool is_pub);
    DeclId parse_static_assert_decl();
    DeclId parse_struct_or_union(bool is_pub, bool is_union);
    DeclId parse_enum(bool is_pub);
    DeclId parse_bitstruct(bool is_pub);
    DeclId parse_static(bool is_pub);
    DeclId parse_fn(bool is_pub, bool is_extern);
    DeclId parse_context(bool is_pub);
    DeclId parse_handler(bool is_pub);
    DeclId parse_macro(bool is_pub);
    DeclId parse_comptime_if_decl();

    // Statements
    ListPool<StmtId>::Slice parse_block();
    StmtId parse_stmt();
    StmtId parse_reg_decl();
    StmtId parse_local_decl();
    StmtId parse_call_stmt(bool ignore_res);
    StmtId parse_if_stmt();
    StmtId parse_while_stmt();
    StmtId parse_loop_stmt();
    StmtId parse_match_stmt();
    StmtId parse_unchecked_stmt();
    StmtId parse_comptime_stmt();
    StmtId parse_inst_or_assign_stmt();

    // Operands
    OperandId parse_operand();

    // Types
    TypeExprId parse_type();

    // Expressions (Pratt parser)
    ExprId parse_expr(int min_prec = 1);
    ExprId parse_primary_expr();
    ExprId parse_aggregate_init();
    static int binary_prec(TokenKind k) noexcept;
    static std::optional<BinaryOp> to_binary_op(TokenKind k) noexcept;

    std::span<const Token> tokens_;
    AstContext& ast_;
    DiagEngine& diag_;
    uint32_t pos_ = 0;
    // Reusable flat scratch stacks (eliminate per-block & per-instruction heap vector allocs!)
    std::vector<StmtId> stmt_scratch_;
    std::vector<OperandId> op_scratch_;
};

}  // namespace aw::fe
