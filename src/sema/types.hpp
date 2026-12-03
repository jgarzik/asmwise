#pragma once

#include "core/handles.hpp"
#include "core/intern.hpp"
#include "core/source.hpp"
#include "frontend/ast.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

namespace aw::sema {

struct TypeTag {};
using TypeId = Id<TypeTag>;

enum class PrimKind : uint8_t {
    Void, Bool,
    U8, U16, U32, U64, Usize,
    I8, I16, I32, I64, Isize,
    F32, F64,
};

struct PrimType { PrimKind kind; };
struct PtrType { TypeId pointee; };
struct OwnedType { TypeId pointee; };
struct ConsumeType { TypeId pointee; };
struct AtomicType { TypeId inner; };
struct ArrayType { TypeId elem; uint64_t length; bool is_flexible = false; };
struct HandlerType { std::string context_name; };
struct FnSigType { std::vector<TypeId> params; TypeId ret; std::string abi; };

struct FieldLayout {
    std::string name;
    TypeId type = TypeId::invalid();
    uint64_t offset = 0;
    uint64_t size = 0;
    uint64_t align = 1;
    std::string guarded_by;
    SourceSpan span{};
};

struct StructType {
    std::string name;
    bool is_union = false;
    fe::LayoutKind layout = fe::LayoutKind::DefaultC;
    uint64_t size = 0;
    uint64_t align = 1;
    std::vector<FieldLayout> fields;

    [[nodiscard]] const FieldLayout* find_field(std::string_view fname) const noexcept {
        for (const auto& f : fields) {
            if (f.name == fname) return &f;
        }
        return nullptr;
    }
};

struct EnumItem {
    std::string name;
    int64_t value = 0;
};
struct EnumType {
    std::string name;
    TypeId backing = TypeId::invalid();
    uint64_t size = 4;
    uint64_t align = 4;
    std::vector<EnumItem> variants;

    [[nodiscard]] std::optional<int64_t> find_variant(std::string_view vname) const noexcept {
        for (const auto& v : variants) {
            if (v.name == vname) return v.value;
        }
        return std::nullopt;
    }
};

struct BitFieldLayout {
    std::string name;
    uint32_t width = 0;
    uint32_t shift = 0;
    uint64_t mask = 0;  // unshifted bitmask ((1 << width) - 1) << shift
};
struct BitstructType {
    std::string name;
    TypeId backing = TypeId::invalid();
    uint64_t size = 8;
    uint64_t align = 8;
    std::vector<BitFieldLayout> fields;

    [[nodiscard]] const BitFieldLayout* find_field(std::string_view fname) const noexcept {
        for (const auto& f : fields) {
            if (f.name == fname) return &f;
        }
        return nullptr;
    }
};

struct TypeNode {
    std::variant<
        PrimType, PtrType, OwnedType, ConsumeType, AtomicType,
        ArrayType, HandlerType, FnSigType, StructType, EnumType, BitstructType
    > kind;
};

class TypeArena {
public:
    TypeArena();

    [[nodiscard]] TypeId lookup_builtin(std::string_view name) const noexcept;
    [[nodiscard]] TypeId make_ptr(TypeId pointee);
    [[nodiscard]] TypeId make_owned(TypeId pointee);
    [[nodiscard]] TypeId make_consume(TypeId pointee);
    [[nodiscard]] TypeId make_atomic(TypeId inner);
    [[nodiscard]] TypeId make_array(TypeId elem, uint64_t len, bool flexible = false);
    [[nodiscard]] TypeId make_handler(std::string ctx_name);
    [[nodiscard]] TypeId make_fn(std::vector<TypeId> params, TypeId ret, std::string abi);
    TypeId add_named(std::string name, TypeNode node);

    [[nodiscard]] TypeId lookup_named(std::string_view name) const noexcept;
    [[nodiscard]] const TypeNode& get(TypeId id) const noexcept { return types_[id]; }
    [[nodiscard]] TypeNode& get_mut(TypeId id) noexcept { return types_[id]; }

    [[nodiscard]] uint64_t size_of(TypeId id) const noexcept;
    [[nodiscard]] uint64_t align_of(TypeId id) const noexcept;
    [[nodiscard]] bool is_integer(TypeId id) const noexcept;
    [[nodiscard]] bool is_signed(TypeId id) const noexcept;
    [[nodiscard]] bool is_pointer_like(TypeId id) const noexcept;
    [[nodiscard]] bool is_owned(TypeId id) const noexcept;
    [[nodiscard]] bool is_consume(TypeId id) const noexcept;
    [[nodiscard]] bool is_atomic(TypeId id) const noexcept;
    [[nodiscard]] TypeId unwrap_pointer(TypeId id) const noexcept;
    [[nodiscard]] TypeId unwrap_atomic(TypeId id) const noexcept;
    [[nodiscard]] std::string to_string(TypeId id) const;

    // Builtin shortcuts
    TypeId ty_void{}, ty_bool{}, ty_u8{}, ty_u16{}, ty_u32{}, ty_u64{}, ty_usize{};
    TypeId ty_i8{}, ty_i16{}, ty_i32{}, ty_i64{}, ty_isize{}, ty_f32{}, ty_f64{};

private:
    Arena<TypeNode, TypeId> types_;
    StringMap<TypeId> named_;
};

[[nodiscard]] constexpr uint64_t align_up(uint64_t v, uint64_t a) noexcept {
    return a <= 1 ? v : (v + a - 1) & ~(a - 1);
}

}  // namespace aw::sema
