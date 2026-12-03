#include "sema/comptime.hpp"

#include "core/overloaded.hpp"
#include "diag_table.hpp"

#include <format>

namespace aw::sema {

ComptimeEval::ComptimeEval(const fe::AstContext& ast, const HirModule& hir, DiagEngine& diag)
    : ast_(ast), hir_(hir), diag_(diag) {}

void ComptimeEval::push_field_var(std::string var_name, ComptimeFieldBinding binding) {
    field_vars_[std::move(var_name)] = std::move(binding);
}

void ComptimeEval::pop_field_var(std::string_view var_name) {
    if (auto it = field_vars_.find(var_name); it != field_vars_.end()) {
        field_vars_.erase(it);
    }
}

std::optional<uint64_t> ComptimeEval::eval_sizeof(fe::TypeExprId tid) const {
    if (!tid.is_valid()) return 0;
    const auto& node = ast_.types[tid];
    return match(
        node.kind,
        [&](const fe::NamedTypeExpr& n) -> std::optional<uint64_t> {
            TypeId found = hir_.types.lookup_named(n.name);
            if (!found.is_valid()) {
                diag_.error(gen::diag_id(gen::DiagCode::E0200), node.span,
                            std::format("undefined type '{}'", n.name));
                return std::nullopt;
            }
            return hir_.types.size_of(found);
        },
        [&](const fe::GenericTypeExpr& g) -> std::optional<uint64_t> {
            if (g.name == "ptr" || g.name == "owned" || g.name == "consume" ||
                g.name == "handler") {
                return uint64_t{8};
            }
            if (g.name == "atomic") return eval_sizeof(g.inner);
            diag_.error(gen::diag_id(gen::DiagCode::E0200), node.span,
                        std::format("unknown generic type '{}'", g.name));
            return std::nullopt;
        },
        [&](const fe::ArrayTypeExpr& a) -> std::optional<uint64_t> {
            auto esz = eval_sizeof(a.elem);
            if (!esz.has_value()) return std::nullopt;
            if (!a.length.is_valid()) return uint64_t{0};
            auto len = eval_int(a.length);
            if (!len.has_value() || *len < 0) return uint64_t{0};
            return (*esz) * static_cast<uint64_t>(*len);
        },
        [&](const fe::FnTypeExpr&) -> std::optional<uint64_t> { return uint64_t{8}; });
}

std::optional<uint64_t> ComptimeEval::eval_alignof(fe::TypeExprId tid) const {
    if (!tid.is_valid()) return 1;
    const auto& node = ast_.types[tid];
    return match(
        node.kind,
        [&](const fe::NamedTypeExpr& n) -> std::optional<uint64_t> {
            TypeId found = hir_.types.lookup_named(n.name);
            if (!found.is_valid()) {
                diag_.error(gen::diag_id(gen::DiagCode::E0200), node.span,
                            std::format("undefined type '{}'", n.name));
                return std::nullopt;
            }
            return hir_.types.align_of(found);
        },
        [&](const fe::GenericTypeExpr& g) -> std::optional<uint64_t> {
            if (g.name == "ptr" || g.name == "owned" || g.name == "consume" ||
                g.name == "handler") {
                return uint64_t{8};
            }
            if (g.name == "atomic") return eval_alignof(g.inner);
            diag_.error(gen::diag_id(gen::DiagCode::E0200), node.span,
                        std::format("unknown generic type '{}'", g.name));
            return std::nullopt;
        },
        [&](const fe::ArrayTypeExpr& a) -> std::optional<uint64_t> {
            return eval_alignof(a.elem);
        },
        [&](const fe::FnTypeExpr&) -> std::optional<uint64_t> { return uint64_t{8}; });
}

const StructType* ComptimeEval::resolve_struct_readonly(fe::TypeExprId tid) const {
    if (!tid.is_valid()) return nullptr;
    const auto& node = ast_.types[tid];
    if (auto* n = std::get_if<fe::NamedTypeExpr>(&node.kind)) {
        TypeId found = hir_.types.lookup_named(n->name);
        if (!found.is_valid()) {
            diag_.error(gen::diag_id(gen::DiagCode::E0200), node.span,
                        std::format("undefined type '{}'", n->name));
            return nullptr;
        }
        return std::get_if<StructType>(&hir_.types.get(found).kind);
    }
    return nullptr;
}

TypeId ComptimeEval::resolve_type_expr(fe::TypeExprId tid, TypeArena& types) const {
    if (!tid.is_valid()) return types.ty_void;
    const auto& node = ast_.types[tid];
    return match(
        node.kind,
        [&](const fe::NamedTypeExpr& n) -> TypeId {
            TypeId found = types.lookup_named(n.name);
            if (!found.is_valid()) {
                diag_.error(gen::diag_id(gen::DiagCode::E0200), node.span,
                            std::format("undefined type '{}'", n.name));
            }
            return found;
        },
        [&](const fe::GenericTypeExpr& g) -> TypeId {
            if (g.name == "ptr") return types.make_ptr(resolve_type_expr(g.inner, types));
            if (g.name == "owned") return types.make_owned(resolve_type_expr(g.inner, types));
            if (g.name == "consume") return types.make_consume(resolve_type_expr(g.inner, types));
            if (g.name == "atomic") return types.make_atomic(resolve_type_expr(g.inner, types));
            if (g.name == "handler") return types.make_handler(std::string(g.ctx_name));
            diag_.error(gen::diag_id(gen::DiagCode::E0200), node.span,
                        std::format("unknown generic type '{}'", g.name));
            return TypeId::invalid();
        },
        [&](const fe::ArrayTypeExpr& a) -> TypeId {
            TypeId elem = resolve_type_expr(a.elem, types);
            if (!a.length.is_valid()) return types.make_array(elem, 0, true);
            auto len = eval_int(a.length);
            if (!len.has_value() || *len < 0) return types.make_array(elem, 0, false);
            return types.make_array(elem, static_cast<uint64_t>(*len), false);
        },
        [&](const fe::FnTypeExpr& f) -> TypeId {
            std::vector<TypeId> ps;
            for (fe::TypeExprId pt : ast_.type_lists.get(f.params)) {
                ps.push_back(resolve_type_expr(pt, types));
            }
            TypeId r = f.ret.is_valid() ? resolve_type_expr(f.ret, types) : types.ty_void;
            return types.make_fn(std::move(ps), r, std::string(f.abi));
        });
}

Result<int64_t> ComptimeEval::eval_int(fe::ExprId eid) const {
    if (!eid.is_valid()) {
        return unexpected(diag_.error(gen::diag_id(gen::DiagCode::E0110), SourceSpan{},
                                      "missing expression in comptime evaluation"));
    }
    const auto& node = ast_.exprs[eid];
    return match(
        node.kind,
        [](const fe::IntLitExpr& e) -> Result<int64_t> { return static_cast<int64_t>(e.value); },
        [](const fe::BoolLitExpr& e) -> Result<int64_t> { return e.value ? 1 : 0; },
        [](const fe::NullLitExpr&) -> Result<int64_t> { return 0; },
        [&](const fe::IdentExpr& e) -> Result<int64_t> {
            // Built-in target reflection predicates
            if (e.name == "is_x86_64") return hir_.target.arch == gen::ArchKind::X86_64 ? 1 : 0;
            if (e.name == "is_aarch64") return hir_.target.arch == gen::ArchKind::AArch64 ? 1 : 0;
            if (e.name == "is_linux") return hir_.target.os == "linux" ? 1 : 0;
            if (e.name == "is_macos") return hir_.target.os == "macos" ? 1 : 0;
            if (e.name == "is_windows") return hir_.target.os == "windows" ? 1 : 0;

            if (auto it = hir_.consts.find(e.name); it != hir_.consts.end()) {
                return it->second;
            }
            return unexpected(diag_.error(
                gen::diag_id(gen::DiagCode::E0110), node.span,
                std::format("'{}' is not a known compile-time constant", e.name)));
        },
        [&](const fe::FieldExpr& e) -> Result<int64_t> {
            // Handle `field_var.offset` / `field_var.size`, `Struct.field`, `Enum.Variant`,
            // `Bitstruct.field.{mask,shift,width}`
            if (auto* base_id = std::get_if<fe::IdentExpr>(&ast_.exprs[e.base].kind)) {
                if (!field_vars_.empty()) {
                    if (auto fv = field_vars_.find(base_id->name); fv != field_vars_.end()) {
                        if (e.field == "offset") return static_cast<int64_t>(fv->second.offset);
                        if (e.field == "size") return static_cast<int64_t>(fv->second.size);
                    }
                }
                TypeId ty = hir_.types.lookup_named(base_id->name);
                if (ty.is_valid()) {
                    if (auto* st = std::get_if<StructType>(&hir_.types.get(ty).kind)) {
                        if (auto* fl = st->find_field(e.field)) {
                            return static_cast<int64_t>(fl->offset);
                        }
                    } else if (auto* en = std::get_if<EnumType>(&hir_.types.get(ty).kind)) {
                        if (auto v = en->find_variant(e.field)) return *v;
                    }
                }
            } else if (auto* mid = std::get_if<fe::FieldExpr>(&ast_.exprs[e.base].kind)) {
                if (auto* root = std::get_if<fe::IdentExpr>(&ast_.exprs[mid->base].kind)) {
                    TypeId ty = hir_.types.lookup_named(root->name);
                    if (ty.is_valid()) {
                        if (auto* bs = std::get_if<BitstructType>(&hir_.types.get(ty).kind)) {
                            if (auto* bf = bs->find_field(mid->field)) {
                                if (e.field == "mask") return static_cast<int64_t>(bf->mask);
                                if (e.field == "shift") return static_cast<int64_t>(bf->shift);
                                if (e.field == "width") return static_cast<int64_t>(bf->width);
                            }
                        }
                    }
                }
            }
            return unexpected(diag_.error(
                gen::diag_id(gen::DiagCode::E0110), node.span,
                std::format("cannot evaluate field expression '.{}' at compile time", e.field)));
        },
        [&](const fe::UnaryExpr& e) -> Result<int64_t> {
            auto sub = eval_int(e.operand);
            if (!sub.has_value()) return sub;
            switch (e.op) {
                case fe::UnaryOp::Neg:
                    return static_cast<int64_t>(uint64_t{0} - static_cast<uint64_t>(*sub));
                case fe::UnaryOp::BitNot: return ~*sub;
                case fe::UnaryOp::LogNot: return *sub == 0 ? 1 : 0;
                case fe::UnaryOp::AddrOf:
                    return unexpected(diag_.error(gen::diag_id(gen::DiagCode::E0110), node.span,
                                                  "address-of is not a scalar integer constant"));
            }
            return 0;
        },
        [&](const fe::BinaryExpr& e) -> Result<int64_t> {
            auto l = eval_int(e.lhs);
            if (!l.has_value()) return l;
            auto r = eval_int(e.rhs);
            if (!r.has_value()) return r;
            int64_t a = *l, b = *r;
            switch (e.op) {
                case fe::BinaryOp::Add:
                    return static_cast<int64_t>(static_cast<uint64_t>(a) + static_cast<uint64_t>(b));
                case fe::BinaryOp::Sub:
                    return static_cast<int64_t>(static_cast<uint64_t>(a) - static_cast<uint64_t>(b));
                case fe::BinaryOp::Mul:
                    return static_cast<int64_t>(static_cast<uint64_t>(a) * static_cast<uint64_t>(b));
                case fe::BinaryOp::Div:
                    if (b == 0 || (a == INT64_MIN && b == -1)) {
                        return unexpected(diag_.error(gen::diag_id(gen::DiagCode::E0112), node.span,
                                                      "division by zero or signed overflow in comptime expression"));
                    }
                    return a / b;
                case fe::BinaryOp::Mod:
                    if (b == 0 || (a == INT64_MIN && b == -1)) {
                        return unexpected(diag_.error(gen::diag_id(gen::DiagCode::E0112), node.span,
                                                      "modulo by zero or signed overflow in comptime expression"));
                    }
                    return a % b;
                case fe::BinaryOp::BitAnd: return a & b;
                case fe::BinaryOp::BitOr: return a | b;
                case fe::BinaryOp::BitXor: return a ^ b;
                case fe::BinaryOp::Shl:
                    if (b < 0 || b >= 64) {
                        return unexpected(diag_.error(gen::diag_id(gen::DiagCode::E0110), node.span,
                                                      "shift count out of range (0..63) in comptime expression"));
                    }
                    return static_cast<int64_t>(static_cast<uint64_t>(a) << static_cast<unsigned>(b));
                case fe::BinaryOp::Shr:
                    if (b < 0 || b >= 64) {
                        return unexpected(diag_.error(gen::diag_id(gen::DiagCode::E0110), node.span,
                                                      "shift count out of range (0..63) in comptime expression"));
                    }
                    return static_cast<int64_t>(static_cast<uint64_t>(a) >> static_cast<unsigned>(b));
                case fe::BinaryOp::Eq: return a == b ? 1 : 0;
                case fe::BinaryOp::Ne: return a != b ? 1 : 0;
                case fe::BinaryOp::Lt:
                case fe::BinaryOp::LtS: return a < b ? 1 : 0;
                case fe::BinaryOp::Le:
                case fe::BinaryOp::LeS: return a <= b ? 1 : 0;
                case fe::BinaryOp::Gt:
                case fe::BinaryOp::GtS: return a > b ? 1 : 0;
                case fe::BinaryOp::Ge:
                case fe::BinaryOp::GeS: return a >= b ? 1 : 0;
                case fe::BinaryOp::LtU:
                    return static_cast<uint64_t>(a) < static_cast<uint64_t>(b) ? 1 : 0;
                case fe::BinaryOp::LeU:
                    return static_cast<uint64_t>(a) <= static_cast<uint64_t>(b) ? 1 : 0;
                case fe::BinaryOp::GtU:
                    return static_cast<uint64_t>(a) > static_cast<uint64_t>(b) ? 1 : 0;
                case fe::BinaryOp::GeU:
                    return static_cast<uint64_t>(a) >= static_cast<uint64_t>(b) ? 1 : 0;
                case fe::BinaryOp::LogAnd: return (a != 0 && b != 0) ? 1 : 0;
                case fe::BinaryOp::LogOr: return (a != 0 || b != 0) ? 1 : 0;
            }
            return 0;
        },
        [&](const fe::SizeofExpr& e) -> Result<int64_t> {
            auto sz = eval_sizeof(e.type);
            if (!sz.has_value()) return unexpected(DiagError{0});
            return static_cast<int64_t>(*sz);
        },
        [&](const fe::AlignofExpr& e) -> Result<int64_t> {
            auto al = eval_alignof(e.type);
            if (!al.has_value()) return unexpected(DiagError{0});
            return static_cast<int64_t>(*al);
        },
        [&](const fe::OffsetofExpr& e) -> Result<int64_t> {
            const StructType* st = resolve_struct_readonly(e.type);
            if (!st) {
                return unexpected(diag_.error(gen::diag_id(gen::DiagCode::E0203), node.span,
                                              "offsetof requires a struct type"));
            }
            auto* fl = st->find_field(e.field);
            if (!fl) {
                return unexpected(diag_.error(
                    gen::diag_id(gen::DiagCode::E0203), node.span,
                    std::format("unknown field '{}' on struct '{}'", e.field, st->name)));
            }
            return static_cast<int64_t>(fl->offset);
        },
        [&](const auto&) -> Result<int64_t> {
            return unexpected(diag_.error(gen::diag_id(gen::DiagCode::E0110), node.span,
                                          "expression cannot be evaluated at compile time"));
        });
}

Result<bool> ComptimeEval::eval_bool(fe::ExprId eid) const {
    return eval_int(eid).transform([](int64_t v) { return v != 0; });
}

}  // namespace aw::sema
