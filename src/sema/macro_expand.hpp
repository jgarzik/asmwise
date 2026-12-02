#pragma once

#include "core/diag.hpp"
#include "core/intern.hpp"
#include "frontend/ast.hpp"
#include "sema/comptime.hpp"
#include "sema/hir.hpp"

#include <vector>

namespace aw::sema {

class MacroExpander {
public:
    MacroExpander(fe::AstContext& ast, HirModule& hir, ComptimeEval& ct,
                  StringInterner& interner, DiagEngine& diag);

    // Expands comptime if/for, static_assert, and typed macros inside a statement list.
    void expand_stmts(std::span<const fe::StmtId> in, std::vector<fe::StmtId>& out,
                      uint32_t depth = 0);

private:
    static constexpr uint32_t kMaxMacroDepth = 32;

    bool validate_macro_arg(const fe::MacroParam& param, fe::OperandId arg_id) const;
    fe::StmtId clone_stmt_with_subst(
        fe::StmtId sid,
        const std::unordered_map<std::string_view, fe::OperandId>& op_subst,
        const std::unordered_map<std::string_view, std::string_view>& lbl_subst);
    fe::OperandId subst_operand(
        fe::OperandId oid,
        const std::unordered_map<std::string_view, fe::OperandId>& op_subst,
        const std::unordered_map<std::string_view, std::string_view>& lbl_subst);
    fe::ExprId subst_expr(
        fe::ExprId eid,
        const std::unordered_map<std::string_view, fe::OperandId>& op_subst);

    fe::AstContext& ast_;
    HirModule& hir_;
    ComptimeEval& ct_;
    StringInterner& interner_;
    DiagEngine& diag_;
    uint32_t hygiene_counter_ = 0;
};

}  // namespace aw::sema
