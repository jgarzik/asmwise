#pragma once

#include "core/handles.hpp"
#include "core/source.hpp"
#include "frontend/token.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace aw::fe {

struct ExprTag {};
struct TypeExprTag {};
struct StmtTag {};
struct DeclTag {};
struct OperandTag {};

using ExprId = Id<ExprTag>;
using TypeExprId = Id<TypeExprTag>;
using StmtId = Id<StmtTag>;
using DeclId = Id<DeclTag>;
using OperandId = Id<OperandTag>;

// ---- Expressions ----

enum class UnaryOp : uint8_t { Neg, BitNot, LogNot, AddrOf };
enum class BinaryOp : uint8_t {
    Add, Sub, Mul, Div, Mod,
    BitAnd, BitOr, BitXor, Shl, Shr,
    Eq, Ne,
    Lt, Le, Gt, Ge,
    LtS, LeS, GtS, GeS,
    LtU, LeU, GtU, GeU,
    LogAnd, LogOr,
};

struct IntLitExpr { uint64_t value = 0; };
struct FloatLitExpr { std::string_view text; };
struct StringLitExpr { std::string_view text; };
struct BoolLitExpr { bool value = false; };
struct NullLitExpr {};
struct IdentExpr { std::string_view name; };
struct FieldExpr { ExprId base; std::string_view field; };
struct IndexExpr { ExprId base; ExprId index; };
struct UnaryExpr { UnaryOp op; ExprId operand; };
struct BinaryExpr { BinaryOp op; ExprId lhs; ExprId rhs; };
struct SizeofExpr { TypeExprId type; };
struct AlignofExpr { TypeExprId type; };
struct OffsetofExpr { TypeExprId type; std::string_view field; };
struct FieldsExpr { TypeExprId type; };
struct CallExpr { std::string_view callee; ListPool<ExprId>::Slice args; };

struct InitField {
    std::string_view field_name;  // empty if indexed or positional
    ExprId index_expr = ExprId::invalid();
    ExprId value = ExprId::invalid();
    SourceSpan span{};
};
struct AggregateInitExpr {
    std::vector<InitField> fields;
    bool has_default = false;
    bool default_zero = false;
    ExprId default_expr = ExprId::invalid();
};

struct ExprNode {
    SourceSpan span{};
    std::variant<
        IntLitExpr, FloatLitExpr, StringLitExpr, BoolLitExpr, NullLitExpr,
        IdentExpr, FieldExpr, IndexExpr, UnaryExpr, BinaryExpr,
        SizeofExpr, AlignofExpr, OffsetofExpr, FieldsExpr, CallExpr,
        AggregateInitExpr
    > kind;
};

// ---- Type Expressions ----

struct NamedTypeExpr { std::string_view name; };
struct GenericTypeExpr {
    std::string_view name;  // ptr, owned, consume, atomic, handler, bits
    TypeExprId inner = TypeExprId::invalid();
    ExprId bit_width = ExprId::invalid();  // for bits<N>
    std::string_view ctx_name;             // for handler<Ctx>
};
struct ArrayTypeExpr {
    TypeExprId elem = TypeExprId::invalid();
    ExprId length = ExprId::invalid();  // invalid => flexible array T[]
};
struct FnTypeExpr {
    ListPool<TypeExprId>::Slice params;
    TypeExprId ret = TypeExprId::invalid();
    std::string_view abi;
};

struct TypeExprNode {
    SourceSpan span{};
    std::variant<NamedTypeExpr, GenericTypeExpr, ArrayTypeExpr, FnTypeExpr> kind;
};

// ---- Operands (for machine instructions) ----

enum class MemWidthHint : uint8_t { None, Byte, Word, Dword, Qword };

struct RegOrSymOp {
    std::string_view name;
    std::string_view subreg;  // e.g. "u32", "u8"
};
struct ImmOp { ExprId expr; };
struct LabelOp { std::string_view name; };
struct MemOp {
    MemWidthHint width = MemWidthHint::None;
    ExprId addr = ExprId::invalid();  // [rbx + rsi*8 + 16] or [obj.field] or [local]
    bool pre_index = false;           // aarch64 [sp, #-16]!
    bool post_index = false;          // aarch64 [sp], #16
    ExprId post_imm = ExprId::invalid();
};
struct ShiftOp {
    std::string_view kind;  // lsl, lsr, asr
    ExprId amount = ExprId::invalid();
};

struct OperandNode {
    SourceSpan span{};
    std::variant<RegOrSymOp, ImmOp, LabelOp, MemOp, ShiftOp> kind;
};

// ---- Statements ----

struct LabelStmt { std::string_view name; };

enum class AutoRegClass : uint8_t { Any, CalleeSaved, CallerSaved };
struct RegDeclStmt {
    std::string_view name;
    TypeExprId type = TypeExprId::invalid();
    bool is_auto = false;
    AutoRegClass auto_class = AutoRegClass::Any;
    std::string_view phys_reg;
    std::vector<std::string_view> excludes;
};

struct LocalDeclStmt {
    std::string_view name;
    TypeExprId type = TypeExprId::invalid();
    ExprId align_expr = ExprId::invalid();
};

struct ScopeStmt { ListPool<StmtId>::Slice body; };

struct InstStmt {
    std::string_view mnemonic;
    ListPool<OperandId>::Slice operands;
    std::string_view flag_out;   // optional `-> flag_name`
    std::string_view flag_in;    // optional `je flag_name, .lbl` (resolved in parser/sema)
};

struct CallStmt {
    std::string_view callee;
    ListPool<OperandId>::Slice args;
    bool has_arg_list = false;
    bool ignore_result = false;
    std::string_view result_reg;     // `-> name`
    std::string_view else_label;     // `else .error`
};

struct ReturnStmt {};

enum class BranchHint : uint8_t { None, Likely, Unlikely };
struct IfStmt {
    ExprId cond = ExprId::invalid();
    BranchHint hint = BranchHint::None;
    ListPool<StmtId>::Slice then_body;
    ListPool<StmtId>::Slice else_body;
};

struct WhileStmt {
    ExprId cond = ExprId::invalid();
    ListPool<StmtId>::Slice body;
};

struct LoopStmt { ListPool<StmtId>::Slice body; };
struct BreakStmt {};
struct ContinueStmt {};

struct MatchArm {
    bool is_else = false;
    ExprId pattern = ExprId::invalid();
    std::string_view jump_label;  // `TAG => .lbl`
    ListPool<StmtId>::Slice body; // or `TAG => { ... }`
    SourceSpan span{};
};
struct MatchStmt {
    ExprId scrutinee = ExprId::invalid();
    std::vector<MatchArm> arms;
};

struct UncheckedStmt {
    std::vector<std::string_view> checks;  // stack, liveness, flags, locks, ownership, or empty=all
    ListPool<StmtId>::Slice body;
};

struct RawAsmStmt { ListPool<StmtId>::Slice body; };
struct OptimizeStmt { ListPool<StmtId>::Slice body; };

struct ComptimeIfStmt {
    ExprId cond = ExprId::invalid();
    ListPool<StmtId>::Slice then_body;
    ListPool<StmtId>::Slice else_body;
};

struct ComptimeForStmt {
    std::string_view var_name;
    ExprId iterable = ExprId::invalid();
    ListPool<StmtId>::Slice body;
};

struct StaticAssertStmt {
    ExprId cond = ExprId::invalid();
    std::string_view message;
};

enum class AssignOp : uint8_t { Set, Add, Sub, BitAnd, BitOr, BitXor };
struct AssignSugarStmt {
    OperandId dst = OperandId::invalid();
    AssignOp op = AssignOp::Set;
    OperandId rhs = OperandId::invalid();
};

struct StmtNode {
    SourceSpan span{};
    std::variant<
        LabelStmt, RegDeclStmt, LocalDeclStmt, ScopeStmt, InstStmt, CallStmt,
        ReturnStmt, IfStmt, WhileStmt, LoopStmt, BreakStmt, ContinueStmt,
        MatchStmt, UncheckedStmt, RawAsmStmt, OptimizeStmt,
        ComptimeIfStmt, ComptimeForStmt, StaticAssertStmt, AssignSugarStmt
    > kind;
};

// ---- Top-Level Declarations ----

enum class LayoutKind : uint8_t { DefaultC, Packed, Explicit };
enum class FrameMode : uint8_t { None, Auto, Manual };

struct StructFieldDecl {
    std::string_view name;
    TypeExprId type = TypeExprId::invalid();
    ExprId explicit_offset = ExprId::invalid();
    std::string_view guarded_by;  // non-empty if inside guarded(mutex) { ... }
    SourceSpan span{};
};

struct ImportDecl { std::string_view path; };

struct ConstDecl {
    bool is_pub = false;
    std::string_view name;
    TypeExprId type = TypeExprId::invalid();
    ExprId value = ExprId::invalid();
};

struct StaticAssertDecl {
    ExprId cond = ExprId::invalid();
    std::string_view message;
};

struct StructDecl {
    bool is_pub = false;
    bool is_union = false;
    std::string_view name;
    LayoutKind layout = LayoutKind::DefaultC;
    ExprId align_expr = ExprId::invalid();
    std::vector<StructFieldDecl> fields;
};

struct EnumVariant {
    std::string_view name;
    ExprId value = ExprId::invalid();
    SourceSpan span{};
};
struct EnumDecl {
    bool is_pub = false;
    std::string_view name;
    TypeExprId backing = TypeExprId::invalid();
    std::vector<EnumVariant> variants;
};

struct BitFieldDecl {
    std::string_view name;
    ExprId width = ExprId::invalid();
    ExprId bit_offset = ExprId::invalid();
    SourceSpan span{};
};
struct BitstructDecl {
    bool is_pub = false;
    std::string_view name;
    TypeExprId backing = TypeExprId::invalid();
    std::vector<BitFieldDecl> fields;
};

struct StaticDecl {
    bool is_pub = false;
    bool is_mut = false;
    std::string_view name;
    TypeExprId type = TypeExprId::invalid();
    ExprId init = ExprId::invalid();
    std::string_view section;
};

struct FnParam {
    std::string_view name;
    TypeExprId type = TypeExprId::invalid();
    std::string_view reg;  // optional `@ rdi`
    SourceSpan span{};
};

struct FnDecl {
    bool is_pub = false;
    bool is_extern = false;
    std::string_view name;
    std::vector<FnParam> params;
    TypeExprId ret_type = TypeExprId::invalid();
    std::string_view ret_reg;
    std::string_view abi;
    FrameMode frame = FrameMode::None;
    ExprId fails_pred = ExprId::invalid();
    bool must_check = false;
    bool optimize = false;
    std::vector<std::string_view> clobbers;
    std::vector<std::string_view> unchecked;
    std::string_view acquires_lock;
    std::string_view releases_lock;
    std::string_view requires_lock;
    ListPool<StmtId>::Slice body;
    bool has_body = false;
};

struct ContextBinding {
    std::string_view name;
    TypeExprId type = TypeExprId::invalid();
    std::string_view reg;
    bool is_pinned = true;  // false => input
    SourceSpan span{};
};
struct ContextDecl {
    bool is_pub = false;
    std::string_view name;
    std::string_view entry_kind;  // jump | call
    uint32_t stack_alignment = 16;
    std::vector<ContextBinding> bindings;
    std::vector<std::string_view> scratch;
    std::vector<std::string_view> exits;
};

struct HandlerDecl {
    bool is_pub = false;
    std::string_view name;
    std::string_view context_name;
    std::vector<std::string_view> unchecked;
    ListPool<StmtId>::Slice body;
};

enum class MacroParamKind : uint8_t { Reg, Operand, WritableOperand, Imm, Label, Type, Any };
struct MacroParam {
    std::string_view name;
    MacroParamKind kind = MacroParamKind::Any;
    TypeExprId type_constraint = TypeExprId::invalid();
    SourceSpan span{};
};
struct MacroDecl {
    bool is_pub = false;
    std::string_view name;
    std::vector<std::string_view> type_params;
    std::vector<MacroParam> params;
    std::vector<std::string_view> clobbers;
    ListPool<StmtId>::Slice body;
};

struct ComptimeIfDecl {
    ExprId cond = ExprId::invalid();
    ListPool<DeclId>::Slice then_decls;
    ListPool<DeclId>::Slice else_decls;
};

struct DeclNode {
    SourceSpan span{};
    std::variant<
        ImportDecl, ConstDecl, StaticAssertDecl, StructDecl, EnumDecl, BitstructDecl,
        StaticDecl, FnDecl, ContextDecl, HandlerDecl, MacroDecl, ComptimeIfDecl
    > kind;
};

struct AstContext {
    Arena<ExprNode, ExprId> exprs;
    Arena<TypeExprNode, TypeExprId> types;
    Arena<OperandNode, OperandId> operands;
    Arena<StmtNode, StmtId> stmts;
    Arena<DeclNode, DeclId> decls;

    ListPool<ExprId> expr_lists;
    ListPool<TypeExprId> type_lists;
    ListPool<OperandId> operand_lists;
    ListPool<StmtId> stmt_lists;
    ListPool<DeclId> decl_lists;

    std::vector<DeclId> root_decls;
};

[[nodiscard]] std::string dump_ast(const AstContext& ast);

}  // namespace aw::fe
