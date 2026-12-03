#pragma once

#include "core/diag.hpp"
#include "frontend/ast.hpp"
#include "sema/hir.hpp"

#include <cstdint>
#include <string>
#include <unordered_map>

namespace aw::sema {

struct ComptimeFieldBinding {
    std::string name;
    uint64_t offset = 0;
    uint64_t size = 0;
};

class ComptimeEval {
public:
    ComptimeEval(const fe::AstContext& ast, const HirModule& hir, DiagEngine& diag);

    [[nodiscard]] Result<int64_t> eval_int(fe::ExprId eid) const;
    [[nodiscard]] Result<bool> eval_bool(fe::ExprId eid) const;
    [[nodiscard]] TypeId resolve_type_expr(fe::TypeExprId tid, TypeArena& types) const;
    [[nodiscard]] std::optional<uint64_t> eval_sizeof(fe::TypeExprId tid) const;
    [[nodiscard]] std::optional<uint64_t> eval_alignof(fe::TypeExprId tid) const;
    [[nodiscard]] const StructType* resolve_struct_readonly(fe::TypeExprId tid) const;

    void push_field_var(std::string var_name, ComptimeFieldBinding binding);
    void pop_field_var(std::string_view var_name);

private:
    const fe::AstContext& ast_;
    const HirModule& hir_;
    DiagEngine& diag_;
    StringMap<ComptimeFieldBinding> field_vars_;
};

}  // namespace aw::sema
