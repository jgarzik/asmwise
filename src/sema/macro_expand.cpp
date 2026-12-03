#include "sema/macro_expand.hpp"

#include "core/overloaded.hpp"
#include "diag_table.hpp"

#include <format>

namespace aw::sema {

MacroExpander::MacroExpander(fe::AstContext& ast, HirModule& hir, ComptimeEval& ct,
                             StringInterner& interner, DiagEngine& diag)
    : ast_(ast), hir_(hir), ct_(ct), interner_(interner), diag_(diag) {}

bool MacroExpander::validate_macro_arg(const fe::MacroParam& param, fe::OperandId arg_id) const {
    if (!arg_id.is_valid()) return false;
    const auto& op = ast_.operands[arg_id];
    switch (param.kind) {
        case fe::MacroParamKind::Reg:
            return std::holds_alternative<fe::RegOrSymOp>(op.kind);
        case fe::MacroParamKind::WritableOperand:
            return std::holds_alternative<fe::RegOrSymOp>(op.kind) ||
                   std::holds_alternative<fe::MemOp>(op.kind);
        case fe::MacroParamKind::Imm:
            return std::holds_alternative<fe::ImmOp>(op.kind);
        case fe::MacroParamKind::Label:
            return std::holds_alternative<fe::LabelOp>(op.kind) ||
                   std::holds_alternative<fe::RegOrSymOp>(op.kind);
        case fe::MacroParamKind::Operand:
        case fe::MacroParamKind::Type:
        case fe::MacroParamKind::Any:
            return true;
    }
    return true;
}

fe::ExprId MacroExpander::subst_expr(
    fe::ExprId eid, const std::unordered_map<std::string_view, fe::OperandId>& op_subst) {
    if (!eid.is_valid()) return eid;
    const fe::ExprNode orig = ast_.exprs[eid];
    return match(
        orig.kind,
        [&](const fe::IdentExpr& id) -> fe::ExprId {
            if (auto it = op_subst.find(id.name); it != op_subst.end()) {
                const auto& repl = ast_.operands[it->second];
                if (auto* r = std::get_if<fe::RegOrSymOp>(&repl.kind)) {
                    return ast_.exprs.emplace(fe::ExprNode{orig.span, fe::IdentExpr{r->name}});
                }
                if (auto* im = std::get_if<fe::ImmOp>(&repl.kind)) {
                    return im->expr;
                }
            }
            return eid;
        },
        [&](const fe::FieldExpr& f) -> fe::ExprId {
            // Materialize comptime field variable properties (e.g. `f.offset`, `f.size`) during
            // `comptime for` expansion so each unrolled iteration gets its concrete integer value.
            if (std::holds_alternative<fe::IdentExpr>(ast_.exprs[f.base].kind) &&
                (f.field == "offset" || f.field == "size")) {
                if (auto val = ct_.eval_int(eid); val.has_value()) {
                    return ast_.exprs.emplace(
                        fe::ExprNode{orig.span, fe::IntLitExpr{static_cast<uint64_t>(*val)}});
                }
            }
            fe::ExprId b = subst_expr(f.base, op_subst);
            return ast_.exprs.emplace(fe::ExprNode{orig.span, fe::FieldExpr{b, f.field}});
        },
        [&](const fe::BinaryExpr& b) -> fe::ExprId {
            fe::ExprId l = subst_expr(b.lhs, op_subst);
            fe::ExprId r = subst_expr(b.rhs, op_subst);
            return ast_.exprs.emplace(fe::ExprNode{orig.span, fe::BinaryExpr{b.op, l, r}});
        },
        [&](const fe::UnaryExpr& u) -> fe::ExprId {
            fe::ExprId s = subst_expr(u.operand, op_subst);
            return ast_.exprs.emplace(fe::ExprNode{orig.span, fe::UnaryExpr{u.op, s}});
        },
        [&](const auto&) -> fe::ExprId { return eid; });
}

fe::OperandId MacroExpander::subst_operand(
    fe::OperandId oid,
    const std::unordered_map<std::string_view, fe::OperandId>& op_subst,
    const std::unordered_map<std::string_view, std::string_view>& lbl_subst) {
    if (!oid.is_valid()) return oid;
    const fe::OperandNode orig = ast_.operands[oid];
    return match(
        orig.kind,
        [&](const fe::RegOrSymOp& r) -> fe::OperandId {
            if (auto it = op_subst.find(r.name); it != op_subst.end()) {
                if (r.subreg.empty()) return it->second;
                if (auto* base = std::get_if<fe::RegOrSymOp>(&ast_.operands[it->second].kind)) {
                    return ast_.operands.emplace(
                        fe::OperandNode{orig.span, fe::RegOrSymOp{base->name, r.subreg}});
                }
                return it->second;
            }
            if (r.subreg == "offset" || r.subreg == "size") {
                fe::ExprId base_e = ast_.exprs.emplace(fe::ExprNode{orig.span, fe::IdentExpr{r.name}});
                fe::ExprId fld_e =
                    ast_.exprs.emplace(fe::ExprNode{orig.span, fe::FieldExpr{base_e, r.subreg}});
                if (auto val = ct_.eval_int(fld_e); val.has_value()) {
                    fe::ExprId lit = ast_.exprs.emplace(
                        fe::ExprNode{orig.span, fe::IntLitExpr{static_cast<uint64_t>(*val)}});
                    return ast_.operands.emplace(fe::OperandNode{orig.span, fe::ImmOp{lit}});
                }
            }
            return oid;
        },
        [&](const fe::LabelOp& l) -> fe::OperandId {
            if (auto it = lbl_subst.find(l.name); it != lbl_subst.end()) {
                return ast_.operands.emplace(fe::OperandNode{orig.span, fe::LabelOp{it->second}});
            }
            if (auto it = op_subst.find(l.name); it != op_subst.end()) return it->second;
            return oid;
        },
        [&](const fe::MemOp& m) -> fe::OperandId {
            fe::MemOp nm = m;
            nm.addr = subst_expr(m.addr, op_subst);
            if (m.post_imm.is_valid()) nm.post_imm = subst_expr(m.post_imm, op_subst);
            return ast_.operands.emplace(fe::OperandNode{orig.span, nm});
        },
        [&](const fe::ImmOp& im) -> fe::OperandId {
            fe::ExprId ne = subst_expr(im.expr, op_subst);
            return ast_.operands.emplace(fe::OperandNode{orig.span, fe::ImmOp{ne}});
        },
        [&](const fe::ShiftOp& sh) -> fe::OperandId {
            fe::ExprId ne = subst_expr(sh.amount, op_subst);
            return ast_.operands.emplace(fe::OperandNode{orig.span, fe::ShiftOp{sh.kind, ne}});
        });
}

fe::StmtId MacroExpander::clone_stmt_with_subst(
    fe::StmtId sid,
    const std::unordered_map<std::string_view, fe::OperandId>& op_subst,
    const std::unordered_map<std::string_view, std::string_view>& lbl_subst) {
    const fe::StmtNode orig = ast_.stmts[sid];
    return match(
        orig.kind,
        [&](const fe::LabelStmt& l) -> fe::StmtId {
            std::string_view name = l.name;
            if (auto it = lbl_subst.find(l.name); it != lbl_subst.end()) name = it->second;
            return ast_.stmts.emplace(fe::StmtNode{orig.span, fe::LabelStmt{name}});
        },
        [&](const fe::InstStmt& is) -> fe::StmtId {
            auto orig_ops = ast_.operand_lists.get(is.operands);
            std::vector<fe::OperandId> in_ops(orig_ops.begin(), orig_ops.end());
            std::vector<fe::OperandId> ops;
            ops.reserve(in_ops.size());
            for (fe::OperandId oid : in_ops) {
                ops.push_back(subst_operand(oid, op_subst, lbl_subst));
            }
            fe::InstStmt nis = is;
            nis.operands = ast_.operand_lists.add(ops);
            return ast_.stmts.emplace(fe::StmtNode{orig.span, nis});
        },
        [&](const fe::ScopeStmt& sc) -> fe::StmtId {
            auto orig_body = ast_.stmt_lists.get(sc.body);
            std::vector<fe::StmtId> in_body(orig_body.begin(), orig_body.end());
            std::vector<fe::StmtId> inner;
            inner.reserve(in_body.size());
            for (fe::StmtId c : in_body) {
                inner.push_back(clone_stmt_with_subst(c, op_subst, lbl_subst));
            }
            return ast_.stmts.emplace(
                fe::StmtNode{orig.span, fe::ScopeStmt{ast_.stmt_lists.add(inner)}});
        },
        [&](const fe::CallStmt& cs) -> fe::StmtId {
            fe::CallStmt ncs = cs;
            auto orig_args = ast_.operand_lists.get(cs.args);
            std::vector<fe::OperandId> in_args(orig_args.begin(), orig_args.end());
            std::vector<fe::OperandId> args;
            args.reserve(in_args.size());
            for (fe::OperandId oid : in_args) {
                args.push_back(subst_operand(oid, op_subst, lbl_subst));
            }
            ncs.args = ast_.operand_lists.add(args);
            if (!ncs.else_label.empty()) {
                if (auto it = lbl_subst.find(ncs.else_label); it != lbl_subst.end()) {
                    ncs.else_label = it->second;
                }
            }
            return ast_.stmts.emplace(fe::StmtNode{orig.span, ncs});
        },
        [&](const fe::IfStmt& ifs) -> fe::StmtId {
            fe::IfStmt nifs = ifs;
            nifs.cond = subst_expr(ifs.cond, op_subst);
            auto orig_tb = ast_.stmt_lists.get(ifs.then_body);
            auto orig_eb = ast_.stmt_lists.get(ifs.else_body);
            std::vector<fe::StmtId> in_tb(orig_tb.begin(), orig_tb.end());
            std::vector<fe::StmtId> in_eb(orig_eb.begin(), orig_eb.end());
            std::vector<fe::StmtId> tb, eb;
            for (fe::StmtId c : in_tb) tb.push_back(clone_stmt_with_subst(c, op_subst, lbl_subst));
            for (fe::StmtId c : in_eb) eb.push_back(clone_stmt_with_subst(c, op_subst, lbl_subst));
            nifs.then_body = ast_.stmt_lists.add(tb);
            nifs.else_body = ast_.stmt_lists.add(eb);
            return ast_.stmts.emplace(fe::StmtNode{orig.span, nifs});
        },
        [&](const fe::AssignSugarStmt& as) -> fe::StmtId {
            return ast_.stmts.emplace(fe::StmtNode{
                orig.span,
                fe::AssignSugarStmt{subst_operand(as.dst, op_subst, lbl_subst), as.op,
                                    subst_operand(as.rhs, op_subst, lbl_subst)},
            });
        },
        [&](const auto&) -> fe::StmtId { return sid; });
}

void MacroExpander::expand_stmts(std::span<const fe::StmtId> in, std::vector<fe::StmtId>& out,
                                 uint32_t depth) {
    if (in.empty()) return;
    // Fast-path: copy slice only if we need to recurse/mutate ast_.stmt_lists.
    // First reserve out to avoid repeated reallocs.
    out.reserve(out.size() + in.size());
    std::vector<fe::StmtId> input(in.begin(), in.end());
    const bool has_macros = !hir_.macros.empty();

    for (fe::StmtId sid : input) {
        const auto& kind = ast_.stmts[sid].kind;

        // Ultra-fast path for the 95% common statement kinds (no StmtNode copy!)
        if (const auto* is = std::get_if<fe::InstStmt>(&kind)) {
            if (!has_macros) {
                out.push_back(sid);
                continue;
            }
            auto it = hir_.macros.find(is->mnemonic);
            if (it == hir_.macros.end()) {
                out.push_back(sid);
                continue;
            }
            SourceSpan span = ast_.stmts[sid].span;
            if (depth >= kMaxMacroDepth) {
                diag_.error(gen::diag_id(gen::DiagCode::E0121), span,
                            std::format("macro '{}' exceeded recursion depth limit",
                                        is->mnemonic));
                continue;
            }
            const fe::MacroDecl* mac = it->second;
            auto args = ast_.operand_lists.get(is->operands);
            if (args.size() != mac->params.size()) {
                diag_.error(gen::diag_id(gen::DiagCode::E0120), span,
                            std::format("macro '{}' expects {} argument(s), got {}",
                                        mac->name, mac->params.size(), args.size()));
                continue;
            }
            std::unordered_map<std::string_view, fe::OperandId> op_subst;
            bool ok = true;
            for (std::size_t i = 0; i < args.size(); ++i) {
                if (!validate_macro_arg(mac->params[i], args[i])) {
                    diag_.error(
                        gen::diag_id(gen::DiagCode::E0122), ast_.operands[args[i]].span,
                        std::format("macro '{}' argument '{}' does not satisfy parameter kind",
                                    mac->name, mac->params[i].name));
                    ok = false;
                }
                op_subst[mac->params[i].name] = args[i];
            }
            if (!ok) continue;

            uint32_t hid = ++hygiene_counter_;
            std::unordered_map<std::string_view, std::string_view> lbl_subst;
            auto raw_body = ast_.stmt_lists.get(mac->body);
            std::vector<fe::StmtId> body_stmts(raw_body.begin(), raw_body.end());
            for (fe::StmtId bs : body_stmts) {
                if (auto* ls = std::get_if<fe::LabelStmt>(&ast_.stmts[bs].kind)) {
                    std::string fresh = std::format(".__m{}_{}", hid, ls->name);
                    lbl_subst[ls->name] = interner_.view(interner_.intern(fresh));
                }
            }

            std::vector<fe::StmtId> cloned;
            cloned.reserve(body_stmts.size());
            for (fe::StmtId bs : body_stmts) {
                fe::StmtId cs = clone_stmt_with_subst(bs, op_subst, lbl_subst);
                cloned.push_back(cs);
            }

            std::size_t before = out.size();
            expand_stmts(cloned, out, depth + 1);

            if (!mac->clobbers.empty() && out.size() > before) {
                HirMacroEffect eff;
                for (auto c : mac->clobbers) eff.clobbers.emplace_back(c);
                hir_.stmt_macro_effects[out.back().raw] = std::move(eff);
            }
            continue;
        }

        if (std::holds_alternative<fe::LabelStmt>(kind) ||
            std::holds_alternative<fe::RegDeclStmt>(kind) ||
            std::holds_alternative<fe::LocalDeclStmt>(kind) ||
            std::holds_alternative<fe::CallStmt>(kind) ||
            std::holds_alternative<fe::ReturnStmt>(kind) ||
            std::holds_alternative<fe::BreakStmt>(kind) ||
            std::holds_alternative<fe::ContinueStmt>(kind) ||
            std::holds_alternative<fe::AssignSugarStmt>(kind) ||
            std::holds_alternative<fe::RawAsmStmt>(kind)) {
            out.push_back(sid);
            continue;
        }

        if (const auto* sa = std::get_if<fe::StaticAssertStmt>(&kind)) {
            auto res = ct_.eval_bool(sa->cond);
            if (res.has_value() && !*res) {
                diag_.error(gen::diag_id(gen::DiagCode::E0111), ast_.stmts[sid].span,
                            sa->message.empty() ? "static_assert failed"
                                                : std::string(sa->message));
            }
            continue;
        }

        if (const auto* cif = std::get_if<fe::ComptimeIfStmt>(&kind)) {
            auto cond = cif->cond;
            auto tb = cif->then_body;
            auto eb = cif->else_body;
            auto res = ct_.eval_bool(cond);
            if (res.has_value()) {
                auto branch = *res ? ast_.stmt_lists.get(tb) : ast_.stmt_lists.get(eb);
                expand_stmts(branch, out, depth);
            }
            continue;
        }

        if (const auto* cfor = std::get_if<fe::ComptimeForStmt>(&kind)) {
            auto iter_expr = cfor->iterable;
            auto var_name = cfor->var_name;
            auto cfor_body = cfor->body;
            if (auto* fe_fields = std::get_if<fe::FieldsExpr>(&ast_.exprs[iter_expr].kind)) {
                if (const StructType* st = ct_.resolve_struct_readonly(fe_fields->type)) {
                    auto raw_body = ast_.stmt_lists.get(cfor_body);
                    std::vector<fe::StmtId> body_copy(raw_body.begin(), raw_body.end());
                    std::unordered_map<std::string_view, fe::OperandId> empty_op;
                    std::unordered_map<std::string_view, std::string_view> empty_lbl;
                    for (const auto& f : st->fields) {
                        ct_.push_field_var(std::string(var_name),
                                           ComptimeFieldBinding{f.name, f.offset, f.size});
                        std::vector<fe::StmtId> cloned;
                        cloned.reserve(body_copy.size());
                        for (fe::StmtId bs : body_copy) {
                            cloned.push_back(clone_stmt_with_subst(bs, empty_op, empty_lbl));
                        }
                        expand_stmts(cloned, out, depth);
                        ct_.pop_field_var(var_name);
                    }
                }
            }
            continue;
        }

        // Recursively expand nested blocks (`scope`, `if`, `while`, `loop`, `unchecked`, `optimize`, `match`)
        const fe::StmtNode node = ast_.stmts[sid];
        if (auto* sc = std::get_if<fe::ScopeStmt>(&node.kind)) {
            std::vector<fe::StmtId> inner;
            expand_stmts(ast_.stmt_lists.get(sc->body), inner, depth);
            ast_.stmts[sid].kind = fe::ScopeStmt{ast_.stmt_lists.add(inner)};
        } else if (auto* ifs = std::get_if<fe::IfStmt>(&node.kind)) {
            std::vector<fe::StmtId> tb, eb;
            expand_stmts(ast_.stmt_lists.get(ifs->then_body), tb, depth);
            expand_stmts(ast_.stmt_lists.get(ifs->else_body), eb, depth);
            fe::IfStmt copy = *ifs;
            copy.then_body = ast_.stmt_lists.add(tb);
            copy.else_body = ast_.stmt_lists.add(eb);
            ast_.stmts[sid].kind = copy;
        } else if (auto* ws = std::get_if<fe::WhileStmt>(&node.kind)) {
            std::vector<fe::StmtId> body;
            expand_stmts(ast_.stmt_lists.get(ws->body), body, depth);
            ast_.stmts[sid].kind = fe::WhileStmt{ws->cond, ast_.stmt_lists.add(body)};
        } else if (auto* ls = std::get_if<fe::LoopStmt>(&node.kind)) {
            std::vector<fe::StmtId> body;
            expand_stmts(ast_.stmt_lists.get(ls->body), body, depth);
            ast_.stmts[sid].kind = fe::LoopStmt{ast_.stmt_lists.add(body)};
        } else if (auto* us = std::get_if<fe::UncheckedStmt>(&node.kind)) {
            std::vector<fe::StmtId> body;
            expand_stmts(ast_.stmt_lists.get(us->body), body, depth);
            fe::UncheckedStmt copy = *us;
            copy.body = ast_.stmt_lists.add(body);
            ast_.stmts[sid].kind = std::move(copy);
        } else if (auto* os = std::get_if<fe::OptimizeStmt>(&node.kind)) {
            std::vector<fe::StmtId> body;
            expand_stmts(ast_.stmt_lists.get(os->body), body, depth);
            ast_.stmts[sid].kind = fe::OptimizeStmt{ast_.stmt_lists.add(body)};
        } else if (auto* ms = std::get_if<fe::MatchStmt>(&node.kind)) {
            fe::MatchStmt copy = *ms;
            for (auto& arm : copy.arms) {
                if (!arm.body.empty()) {
                    std::vector<fe::StmtId> ab;
                    expand_stmts(ast_.stmt_lists.get(arm.body), ab, depth);
                    arm.body = ast_.stmt_lists.add(ab);
                }
            }
            ast_.stmts[sid].kind = std::move(copy);
        }
        out.push_back(sid);
    }
}

}  // namespace aw::sema
