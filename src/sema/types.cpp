#include "sema/types.hpp"

#include "core/overloaded.hpp"

#include <format>

namespace aw::sema {

TypeArena::TypeArena() {
    auto reg = [&](std::string_view name, PrimKind k) {
        TypeId id = types_.emplace(TypeNode{PrimType{k}});
        named_.emplace(std::string(name), id);
        return id;
    };
    ty_void = reg("void", PrimKind::Void);
    ty_bool = reg("bool", PrimKind::Bool);
    ty_u8 = reg("u8", PrimKind::U8);
    ty_u16 = reg("u16", PrimKind::U16);
    ty_u32 = reg("u32", PrimKind::U32);
    ty_u64 = reg("u64", PrimKind::U64);
    ty_usize = reg("usize", PrimKind::Usize);
    ty_i8 = reg("i8", PrimKind::I8);
    ty_i16 = reg("i16", PrimKind::I16);
    ty_i32 = reg("i32", PrimKind::I32);
    ty_i64 = reg("i64", PrimKind::I64);
    ty_isize = reg("isize", PrimKind::Isize);
    ty_f32 = reg("f32", PrimKind::F32);
    ty_f64 = reg("f64", PrimKind::F64);
}

TypeId TypeArena::lookup_builtin(std::string_view name) const noexcept {
    return lookup_named(name);
}

TypeId TypeArena::lookup_named(std::string_view name) const noexcept {
    auto it = named_.find(std::string(name));
    return it != named_.end() ? it->second : TypeId::invalid();
}

TypeId TypeArena::make_ptr(TypeId pointee) {
    return types_.emplace(TypeNode{PtrType{pointee}});
}
TypeId TypeArena::make_owned(TypeId pointee) {
    return types_.emplace(TypeNode{OwnedType{pointee}});
}
TypeId TypeArena::make_consume(TypeId pointee) {
    return types_.emplace(TypeNode{ConsumeType{pointee}});
}
TypeId TypeArena::make_atomic(TypeId inner) {
    return types_.emplace(TypeNode{AtomicType{inner}});
}
TypeId TypeArena::make_array(TypeId elem, uint64_t len, bool flexible) {
    return types_.emplace(TypeNode{ArrayType{elem, len, flexible}});
}
TypeId TypeArena::make_handler(std::string ctx_name) {
    return types_.emplace(TypeNode{HandlerType{std::move(ctx_name)}});
}
TypeId TypeArena::make_fn(std::vector<TypeId> params, TypeId ret, std::string abi) {
    return types_.emplace(TypeNode{FnSigType{std::move(params), ret, std::move(abi)}});
}
TypeId TypeArena::add_named(std::string name, TypeNode node) {
    TypeId id = types_.emplace(std::move(node));
    named_[name] = id;
    return id;
}

uint64_t TypeArena::size_of(TypeId id) const noexcept {
    if (!id.is_valid()) return 0;
    return match(
        types_[id].kind,
        [](const PrimType& p) -> uint64_t {
            switch (p.kind) {
                case PrimKind::Void: return 0;
                case PrimKind::Bool:
                case PrimKind::U8:
                case PrimKind::I8: return 1;
                case PrimKind::U16:
                case PrimKind::I16: return 2;
                case PrimKind::U32:
                case PrimKind::I32:
                case PrimKind::F32: return 4;
                case PrimKind::U64:
                case PrimKind::I64:
                case PrimKind::Usize:
                case PrimKind::Isize:
                case PrimKind::F64: return 8;
            }
            return 0;
        },
        [](const PtrType&) -> uint64_t { return 8; },
        [](const OwnedType&) -> uint64_t { return 8; },
        [](const ConsumeType&) -> uint64_t { return 8; },
        [&](const AtomicType& a) -> uint64_t { return size_of(a.inner); },
        [&](const ArrayType& a) -> uint64_t { return a.is_flexible ? 0 : size_of(a.elem) * a.length; },
        [](const HandlerType&) -> uint64_t { return 8; },
        [](const FnSigType&) -> uint64_t { return 8; },
        [](const StructType& s) -> uint64_t { return s.size; },
        [](const EnumType& e) -> uint64_t { return e.size; },
        [](const BitstructType& b) -> uint64_t { return b.size; });
}

uint64_t TypeArena::align_of(TypeId id) const noexcept {
    if (!id.is_valid()) return 1;
    return match(
        types_[id].kind,
        [&](const PrimType&) -> uint64_t {
            uint64_t s = size_of(id);
            return s == 0 ? 1 : s;
        },
        [](const PtrType&) -> uint64_t { return 8; },
        [](const OwnedType&) -> uint64_t { return 8; },
        [](const ConsumeType&) -> uint64_t { return 8; },
        [&](const AtomicType& a) -> uint64_t { return align_of(a.inner); },
        [&](const ArrayType& a) -> uint64_t { return align_of(a.elem); },
        [](const HandlerType&) -> uint64_t { return 8; },
        [](const FnSigType&) -> uint64_t { return 8; },
        [](const StructType& s) -> uint64_t { return s.align; },
        [](const EnumType& e) -> uint64_t { return e.align; },
        [](const BitstructType& b) -> uint64_t { return b.align; });
}

bool TypeArena::is_integer(TypeId id) const noexcept {
    if (!id.is_valid()) return false;
    if (auto* p = std::get_if<PrimType>(&types_[id].kind)) {
        return p->kind != PrimKind::Void && p->kind != PrimKind::F32 && p->kind != PrimKind::F64;
    }
    return std::holds_alternative<EnumType>(types_[id].kind) ||
           std::holds_alternative<BitstructType>(types_[id].kind);
}

bool TypeArena::is_signed(TypeId id) const noexcept {
    if (!id.is_valid()) return false;
    if (auto* p = std::get_if<PrimType>(&types_[id].kind)) {
        return p->kind == PrimKind::I8 || p->kind == PrimKind::I16 ||
               p->kind == PrimKind::I32 || p->kind == PrimKind::I64 ||
               p->kind == PrimKind::Isize;
    }
    return false;
}

bool TypeArena::is_pointer_like(TypeId id) const noexcept {
    if (!id.is_valid()) return false;
    return std::holds_alternative<PtrType>(types_[id].kind) ||
           std::holds_alternative<OwnedType>(types_[id].kind) ||
           std::holds_alternative<ConsumeType>(types_[id].kind);
}

bool TypeArena::is_owned(TypeId id) const noexcept {
    return id.is_valid() && std::holds_alternative<OwnedType>(types_[id].kind);
}

bool TypeArena::is_consume(TypeId id) const noexcept {
    return id.is_valid() && std::holds_alternative<ConsumeType>(types_[id].kind);
}

bool TypeArena::is_atomic(TypeId id) const noexcept {
    return id.is_valid() && std::holds_alternative<AtomicType>(types_[id].kind);
}

TypeId TypeArena::unwrap_pointer(TypeId id) const noexcept {
    if (!id.is_valid()) return TypeId::invalid();
    if (auto* p = std::get_if<PtrType>(&types_[id].kind)) return p->pointee;
    if (auto* o = std::get_if<OwnedType>(&types_[id].kind)) return o->pointee;
    if (auto* c = std::get_if<ConsumeType>(&types_[id].kind)) return c->pointee;
    return TypeId::invalid();
}

TypeId TypeArena::unwrap_atomic(TypeId id) const noexcept {
    if (!id.is_valid()) return TypeId::invalid();
    if (auto* a = std::get_if<AtomicType>(&types_[id].kind)) return a->inner;
    return id;
}

std::string TypeArena::to_string(TypeId id) const {
    if (!id.is_valid()) return "<invalid>";
    return match(
        types_[id].kind,
        [](const PrimType& p) -> std::string {
            switch (p.kind) {
                case PrimKind::Void: return "void";
                case PrimKind::Bool: return "bool";
                case PrimKind::U8: return "u8";
                case PrimKind::U16: return "u16";
                case PrimKind::U32: return "u32";
                case PrimKind::U64: return "u64";
                case PrimKind::Usize: return "usize";
                case PrimKind::I8: return "i8";
                case PrimKind::I16: return "i16";
                case PrimKind::I32: return "i32";
                case PrimKind::I64: return "i64";
                case PrimKind::Isize: return "isize";
                case PrimKind::F32: return "f32";
                case PrimKind::F64: return "f64";
            }
            return "?";
        },
        [&](const PtrType& p) { return std::format("ptr<{}>", to_string(p.pointee)); },
        [&](const OwnedType& o) { return std::format("owned<{}>", to_string(o.pointee)); },
        [&](const ConsumeType& c) { return std::format("consume<{}>", to_string(c.pointee)); },
        [&](const AtomicType& a) { return std::format("atomic<{}>", to_string(a.inner)); },
        [&](const ArrayType& a) {
            return a.is_flexible ? std::format("{}[]", to_string(a.elem))
                                 : std::format("[{}:{}]", to_string(a.elem), a.length);
        },
        [](const HandlerType& h) { return std::format("handler<{}>", h.context_name); },
        [](const FnSigType&) -> std::string { return "fn(...)"; },
        [](const StructType& s) { return s.name; },
        [](const EnumType& e) { return e.name; },
        [](const BitstructType& b) { return b.name; });
}

}  // namespace aw::sema
