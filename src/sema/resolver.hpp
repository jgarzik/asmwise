#pragma once

#include "core/diag.hpp"
#include "core/intern.hpp"
#include "frontend/ast.hpp"
#include "frontend/loader.hpp"
#include "sema/hir.hpp"

namespace aw::sema {

class Resolver {
public:
    Resolver(fe::AstContext& ast, StringInterner& interner, DiagEngine& diag, TargetEnv target);

    [[nodiscard]] HirModule resolve(const fe::ModuleLoader& loader, uint32_t root_module_idx);

private:
    void collect_module_decls(const fe::ModuleLoader& loader, uint32_t mod_idx, bool is_root,
                              std::vector<bool>& visited, std::vector<fe::DeclId>& active_decls);
    void resolve_enum(const fe::EnumDecl& ed, SourceSpan span, HirModule& hir);
    void resolve_bitstruct(const fe::BitstructDecl& bd, SourceSpan span, HirModule& hir);
    void resolve_struct(const fe::StructDecl& sd, SourceSpan span, HirModule& hir);
    void resolve_static(const fe::StaticDecl& sd, SourceSpan span, HirModule& hir);
    void resolve_context(const fe::ContextDecl& cd, SourceSpan span, HirModule& hir);
    void resolve_fn(const fe::FnDecl& fd, SourceSpan span, HirModule& hir);
    void resolve_handler(const fe::HandlerDecl& hd, SourceSpan span, HirModule& hir);

    void materialize_init(fe::ExprId init_expr, TypeId ty, uint64_t base_offset,
                          HirStatic& out_static, const HirModule& hir);

    fe::AstContext& ast_;
    StringInterner& interner_;
    DiagEngine& diag_;
    TargetEnv target_;
};

}  // namespace aw::sema
