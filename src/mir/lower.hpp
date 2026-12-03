#pragma once

#include "abi_tables.hpp"
#include "arch/aarch64/arch.hpp"
#include "arch/concept.hpp"
#include "arch/x86_64/arch.hpp"
#include "core/diag.hpp"
#include "core/overloaded.hpp"
#include "diag_table.hpp"
#include "frontend/ast.hpp"
#include "mir/mir.hpp"
#include "sema/comptime.hpp"
#include "sema/hir.hpp"

#include <algorithm>
#include <format>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace aw::mir {

namespace detail {

template <arch::TargetArch Arch>
struct RegBinding {
    std::string name;
    sema::TypeId type = sema::TypeId::invalid();
    bool is_vreg = false;
    typename Arch::Reg phys{};
    VRegId vreg = VRegId::invalid();
    SourceSpan span{};
};

template <arch::TargetArch Arch>
struct LowerState {
    const fe::AstContext& ast;
    sema::HirModule& hir;
    DiagEngine& diag;
    sema::ComptimeEval ct;

    MirModule<Arch>* mod = nullptr;
    MirFunc<Arch>* fn = nullptr;
    BlockId cur_block = BlockId::invalid();
    uint32_t label_counter = 0;
    uint8_t cur_unchecked = CHK_NONE;
    bool cur_raw_asm = false;
    bool cur_optimize = false;

    // Lexical scope stack of register bindings
    std::vector<std::vector<RegBinding<Arch>>> reg_scopes;
    // Active loop break/continue labels (interned string_views)
    std::vector<std::pair<std::string_view, std::string_view>> loop_stack;

    LowerState(const fe::AstContext& a, sema::HirModule& h, DiagEngine& d, MirModule<Arch>* m)
        : ast(a), hir(h), diag(d), ct(a, h, d), mod(m) {}

    std::string_view fresh_label(std::string_view prefix) {
        std::string s = std::format(".L{}_{}", prefix, ++label_counter);
        return mod->intern_str(s);
    }

    MirBlock<Arch>& block() { return fn->blocks[cur_block.raw]; }

    void start_block(std::string_view lbl, bool cold = false) {
        BlockId bid = fn->add_block(lbl, cold);
        cur_block = bid;
    }

    void emit(MirInst<Arch> inst) {
        inst.unchecked_mask |= cur_unchecked | fn->unchecked_mask;
        inst.is_raw_asm = inst.is_raw_asm || cur_raw_asm;
        inst.in_optimize = inst.in_optimize || cur_optimize || fn->optimize;
        block().insts.push_back(inst);
    }

    const RegBinding<Arch>* lookup_reg(std::string_view name) const {
        for (auto it = reg_scopes.rbegin(); it != reg_scopes.rend(); ++it) {
            for (const auto& b : *it) {
                if (b.name == name) return &b;
            }
        }
        return nullptr;
    }

    uint16_t lookup_local_idx(std::string_view name) const noexcept {
        for (uint16_t i = 0; i < static_cast<uint16_t>(fn->locals.size()); ++i) {
            if (fn->locals[i].name == name) return i;
        }
        return kNoId;
    }

    void bind_reg(RegBinding<Arch> b) {
        // Check physical register alias collision in current scope (`E0301`)
        if (!b.is_vreg && !reg_scopes.empty()) {
            arch::UnitMask m = Arch::reg_unit_mask(b.phys);
            for (const auto& existing : reg_scopes.back()) {
                if (!existing.is_vreg && Arch::reg_unit_mask(existing.phys).intersects(m)) {
                    diag.error(
                        gen::diag_id(gen::DiagCode::E0301), b.span,
                        std::format("register alias '{}' overlaps existing binding '{}' on physical register '{}'",
                                    b.name, existing.name, Arch::reg_info(b.phys).name));
                }
            }
        }
        if (!reg_scopes.empty()) reg_scopes.back().push_back(std::move(b));
    }

    // Build caller-saved UnitMask for a given ABI
    static arch::UnitMask abi_caller_saved_mask(gen::AbiKind abi) {
        arch::UnitMask m;
        const auto& desc = gen::abi_desc(abi);
        for (uint8_t i = 0; i < desc.caller_saved_count; ++i) {
            m |= Arch::reg_write_mask(static_cast<typename Arch::Reg>(desc.caller_saved[i]));
        }
        return m;
    }

    // Resolve an operand (handles named regs, subregs `x.u32`, typed `[obj.field]`, `[local]`, comptime consts)
    std::optional<MirOperand<Arch>> lower_operand(
        fe::OperandId oid, std::string_view* out_binding_name = nullptr) {
        const auto& on = ast.operands[oid];
        return match(
            on.kind,
            [&](const fe::RegOrSymOp& r) -> std::optional<MirOperand<Arch>> {
                // 1. Named register binding?
                if (const auto* rb = lookup_reg(r.name)) {
                    if (out_binding_name) *out_binding_name = mod->intern_str(rb->name);
                    if (rb->is_vreg) {
                        uint16_t bits = 64;
                        if (r.subreg == "u32" || r.subreg == "i32") bits = 32;
                        else if (r.subreg == "u16" || r.subreg == "i16") bits = 16;
                        else if (r.subreg == "u8" || r.subreg == "i8") bits = 8;
                        return MirOperand<Arch>{VRegOp{rb->vreg, bits}};
                    }
                    typename Arch::Reg pr = rb->phys;
                    if (!r.subreg.empty()) {
                        uint16_t bits = 64;
                        if (r.subreg == "u32" || r.subreg == "i32") bits = 32;
                        else if (r.subreg == "u16" || r.subreg == "i16") bits = 16;
                        else if (r.subreg == "u8" || r.subreg == "i8") bits = 8;
                        auto sr = Arch::subreg(pr, bits);
                        if (!sr.has_value()) {
                            diag.error(gen::diag_id(gen::DiagCode::E0302), on.span,
                                       std::format("invalid subregister '.{}' on '{}'",
                                                   r.subreg, r.name));
                            return std::nullopt;
                        }
                        pr = *sr;
                    }
                    return MirOperand<Arch>{PhysRegOp<Arch>{pr}};
                }
                // 2. Physical register?
                if (auto pr = Arch::parse_reg(r.name)) {
                    if (!r.subreg.empty()) {
                        uint16_t bits = (r.subreg == "u32" || r.subreg == "i32") ? 32
                                      : (r.subreg == "u16" || r.subreg == "i16") ? 16
                                      : (r.subreg == "u8" || r.subreg == "i8") ? 8 : 64;
                        auto sr = Arch::subreg(*pr, bits);
                        if (!sr.has_value()) {
                            diag.error(gen::diag_id(gen::DiagCode::E0302), on.span,
                                       std::format("invalid subregister '.{}' on '{}'",
                                                   r.subreg, r.name));
                            return std::nullopt;
                        }
                        pr = *sr;
                    }
                    return MirOperand<Arch>{PhysRegOp<Arch>{*pr}};
                }
                // 3. Compile-time constant?
                if (auto it = hir.consts.find(r.name); it != hir.consts.end()) {
                    return MirOperand<Arch>{ImmOp{it->second, {}}};
                }
                // 4. Label / external symbol
                return MirOperand<Arch>{LabelOp{r.name, BlockId::invalid()}};
            },
            [&](const fe::LabelOp& l) -> std::optional<MirOperand<Arch>> {
                return MirOperand<Arch>{LabelOp{l.name, BlockId::invalid()}};
            },
            [&](const fe::ShiftOp& sh) -> std::optional<MirOperand<Arch>> {
                uint8_t k = (sh.kind == "lsr") ? 1 : (sh.kind == "asr" ? 2 : 0);
                auto v = ct.eval_int(sh.amount);
                return MirOperand<Arch>{ShiftOp{k, static_cast<uint8_t>(v.value_or(0))}};
            },
            [&](const fe::ImmOp& im) -> std::optional<MirOperand<Arch>> {
                // Address-of `&sym` -> symbol immediate
                if (auto* un = std::get_if<fe::UnaryExpr>(&ast.exprs[im.expr].kind);
                    un && un->op == fe::UnaryOp::AddrOf) {
                    if (auto* id = std::get_if<fe::IdentExpr>(&ast.exprs[un->operand].kind)) {
                        return MirOperand<Arch>{ImmOp{0, id->name}};
                    }
                }
                // Identifier that refers to a static or function symbol
                if (auto* id = std::get_if<fe::IdentExpr>(&ast.exprs[im.expr].kind)) {
                    if (hir.find_static(id->name) || hir.find_fn(id->name)) {
                        return MirOperand<Arch>{ImmOp{0, id->name}};
                    }
                }
                auto v = ct.eval_int(im.expr);
                if (v.has_value()) return MirOperand<Arch>{ImmOp{*v, {}}};
                return std::nullopt;
            },
            [&](const fe::MemOp& m) -> std::optional<MirOperand<Arch>> {
                return lower_mem_operand(m, on.span);
            });
    }

    std::optional<MirOperand<Arch>> lower_mem_operand(const fe::MemOp& m, SourceSpan span) {
        MemOp<Arch> mm;
        if (m.width == fe::MemWidthHint::Byte) mm.width_bytes = 1;
        else if (m.width == fe::MemWidthHint::Word) mm.width_bytes = 2;
        else if (m.width == fe::MemWidthHint::Dword) mm.width_bytes = 4;
        else if (m.width == fe::MemWidthHint::Qword) mm.width_bytes = 8;
        mm.pre_index = m.pre_index;
        mm.post_index = m.post_index;
        if (m.post_index && m.post_imm.is_valid()) {
            auto pv = ct.eval_int(m.post_imm);
            if (pv.has_value()) mm.disp = *pv;
        }

        // Case 1: Typed field access `[obj.field]` or nested `[obj.base.field]`!
        if (std::holds_alternative<fe::FieldExpr>(ast.exprs[m.addr].kind)) {
            std::vector<std::string_view> chain;
            fe::ExprId cur_e = m.addr;
            while (auto* f = std::get_if<fe::FieldExpr>(&ast.exprs[cur_e].kind)) {
                chain.push_back(f->field);
                cur_e = f->base;
            }
            if (auto* root_id = std::get_if<fe::IdentExpr>(&ast.exprs[cur_e].kind)) {
                if (const auto* rb = lookup_reg(root_id->name)) {
                    if (rb->is_vreg) mm.base_vreg = rb->vreg;
                    else mm.base = rb->phys;

                    sema::TypeId cur_ty = hir.types.unwrap_pointer(rb->type);
                    if (!cur_ty.is_valid()) cur_ty = rb->type;
                    int64_t total_off = 0;
                    uint8_t field_sz = 0;
                    for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
                        auto* st = std::get_if<sema::StructType>(&hir.types.get(cur_ty).kind);
                        if (!st) {
                            diag.error(gen::diag_id(gen::DiagCode::E0203), span,
                                       std::format("'{}' is not a pointer to struct for field '.{}'",
                                                   root_id->name, *it));
                            return std::nullopt;
                        }
                        const auto* fl = st->find_field(*it);
                        if (!fl) {
                            diag.error(gen::diag_id(gen::DiagCode::E0203), span,
                                       std::format("unknown field '{}' on struct '{}'", *it, st->name));
                            return std::nullopt;
                        }
                        total_off += static_cast<int64_t>(fl->offset);
                        field_sz = static_cast<uint8_t>(fl->size);
                        if (!fl->guarded_by.empty()) {
                            mm.field_guard_id = fn->intern_lock(mod->intern_str(fl->guarded_by));
                        }
                        if (hir.types.is_atomic(fl->type)) {
                            mm.field_is_atomic = true;
                            fn->has_locks_or_atomics = true;
                        }
                        cur_ty = hir.types.unwrap_atomic(fl->type);
                    }
                    mm.disp = total_off;
                    mm.typed_field_bytes = field_sz;
                    if (mm.width_bytes == 0) mm.width_bytes = field_sz;
                    return MirOperand<Arch>{mm};
                }
            }
        }

        // Case 2: Stack local variable `[saved_value]`!
        if (auto* id = std::get_if<fe::IdentExpr>(&ast.exprs[m.addr].kind)) {
            if (uint16_t lidx = lookup_local_idx(id->name); lidx != kNoId) {
                const auto& loc = fn->locals[lidx];
                mm.base = Arch::kFramePtr;
                mm.disp = loc.rbp_offset;
                mm.local_idx = lidx;
                mm.typed_field_bytes = static_cast<uint8_t>(loc.size);
                if (mm.width_bytes == 0) mm.width_bytes = static_cast<uint8_t>(loc.size);
                return MirOperand<Arch>{mm};
            }
            if (hir.find_static(id->name)) {
                mm.rip_rel = std::is_same_v<Arch, arch::X86_64>;
                mm.symbol = id->name;
                return MirOperand<Arch>{mm};
            }
        }

        // Case 3: General addressing expression `[base + idx*scale + disp]`
        auto parse_addr = [&](auto&& self, fe::ExprId eid, int64_t sign) -> void {
            if (!eid.is_valid()) return;
            const auto& en = ast.exprs[eid];
            if (auto* b = std::get_if<fe::BinaryExpr>(&en.kind)) {
                if (b->op == fe::BinaryOp::Add) {
                    self(self, b->lhs, sign);
                    self(self, b->rhs, sign);
                    return;
                }
                if (b->op == fe::BinaryOp::Sub) {
                    self(self, b->lhs, sign);
                    self(self, b->rhs, -sign);
                    return;
                }
                if (b->op == fe::BinaryOp::Mul) {
                    auto* lid = std::get_if<fe::IdentExpr>(&ast.exprs[b->lhs].kind);
                    auto rv = ct.eval_int(b->rhs);
                    if (lid && rv.has_value()) {
                        if (const auto* rb = lookup_reg(lid->name); rb && !rb->is_vreg) {
                            mm.index = rb->phys;
                            mm.scale = static_cast<uint8_t>(*rv);
                            return;
                        }
                        if (auto pr = Arch::parse_reg(lid->name)) {
                            mm.index = *pr;
                            mm.scale = static_cast<uint8_t>(*rv);
                            return;
                        }
                    }
                }
            }
            if (auto* id = std::get_if<fe::IdentExpr>(&en.kind)) {
                if (id->name == "rip") {
                    mm.rip_rel = true;
                    return;
                }
                if (const auto* rb = lookup_reg(id->name)) {
                    if (rb->is_vreg) mm.base_vreg = rb->vreg;
                    else if (!mm.base.has_value()) mm.base = rb->phys;
                    else { mm.index = rb->phys; mm.scale = 1; }
                    return;
                }
                if (auto pr = Arch::parse_reg(id->name)) {
                    if (!mm.base.has_value()) mm.base = *pr;
                    else { mm.index = *pr; mm.scale = 1; }
                    return;
                }
                if (auto it = hir.consts.find(id->name); it != hir.consts.end()) {
                    mm.disp += sign * it->second;
                    return;
                }
                if (hir.find_static(id->name)) {
                    mm.symbol = id->name;
                    return;
                }
            }
            auto v = ct.eval_int(eid);
            if (v.has_value()) mm.disp += sign * (*v);
        };
        parse_addr(parse_addr, m.addr, 1);
        return MirOperand<Arch>{std::move(mm)};
    }

    // Check typed memory field width mismatch (`E0204`)
    void check_mem_width(const MirInst<Arch>& inst) {
        if (inst.mnemonic == "lea" || inst.mnemonic == "movzx" || inst.mnemonic == "movsx" ||
            inst.mnemonic == "movsxd" || inst.mnemonic == "ldrsw" || inst.mnemonic == "ldrb" ||
            inst.mnemonic == "ldrh") {
            return;
        }
        uint8_t mem_field_bytes = 0;
        uint8_t reg_bytes = 0;
        for (const auto& op : inst.ops) {
            if (auto* m = std::get_if<MemOp<Arch>>(&op)) {
                if (m->typed_field_bytes > 0) mem_field_bytes = m->typed_field_bytes;
            } else if (auto* pr = std::get_if<PhysRegOp<Arch>>(&op)) {
                reg_bytes = static_cast<uint8_t>(Arch::reg_info(pr->reg).bits / 8);
            }
        }
        if (mem_field_bytes > 0 && reg_bytes > 0 && mem_field_bytes != reg_bytes) {
            diag.error(gen::diag_id(gen::DiagCode::E0204), inst.span,
                       std::format("memory operand width mismatch: typed field is {} byte(s), "
                                   "but register operand is {} byte(s)",
                                   mem_field_bytes, reg_bytes));
        }
    }

    // Emit function prologue for `frame(auto)`
    void emit_prologue(SourceSpan span) {
        if (fn->frame != fe::FrameMode::Auto) return;
        const auto& abi = gen::abi_desc(fn->abi);
        uint32_t total = static_cast<uint32_t>(
            sema::align_up(fn->frame_size + abi.shadow_space, abi.stack_align));
        fn->frame_size = total;

        if constexpr (std::is_same_v<Arch, arch::X86_64>) {
            using Reg = gen::x86_64::Reg;
            MirInst<Arch> p0;
            p0.mnemonic = "push";
            p0.ops = {PhysRegOp<Arch>{Reg::RBP}};
            p0.span = span;
            p0.cfi = CfiOp{CfiKind::DefCfaOffset, 6, 5, 16, false};
            emit(std::move(p0));

            MirInst<Arch> p1;
            p1.mnemonic = "mov";
            p1.ops = {PhysRegOp<Arch>{Reg::RBP}, PhysRegOp<Arch>{Reg::RSP}};
            p1.span = span;
            p1.cfi = CfiOp{CfiKind::DefCfaRegister, 6, 5, 0, total == 0};
            emit(std::move(p1));

            if (total > 0) {
                MirInst<Arch> p2;
                p2.mnemonic = "sub";
                p2.ops = {PhysRegOp<Arch>{Reg::RSP}, ImmOp{static_cast<int64_t>(total), {}}};
                p2.span = span;
                p2.cfi = CfiOp{CfiKind::AllocStack, 0, 0, static_cast<int32_t>(total), true};
                emit(std::move(p2));
            }
        } else {
            using Reg = gen::aarch64::Reg;
            MemOp<Arch> pre;
            pre.base = Reg::SP;
            pre.disp = -16;
            pre.pre_index = true;
            MirInst<Arch> p0;
            p0.mnemonic = "stp";
            p0.ops = {PhysRegOp<Arch>{Reg::X29}, PhysRegOp<Arch>{Reg::X30}, pre};
            p0.span = span;
            p0.cfi = CfiOp{CfiKind::DefCfaOffset, 0, 0, 16, false};
            emit(std::move(p0));

            MirInst<Arch> p1;
            p1.mnemonic = "mov";
            p1.ops = {PhysRegOp<Arch>{Reg::X29}, PhysRegOp<Arch>{Reg::SP}};
            p1.span = span;
            p1.cfi = CfiOp{CfiKind::DefCfaRegister, 29, 29, 0, total == 0};
            emit(std::move(p1));

            if (total > 0) {
                MirInst<Arch> p2;
                p2.mnemonic = "sub";
                p2.ops = {PhysRegOp<Arch>{Reg::SP}, PhysRegOp<Arch>{Reg::SP},
                          ImmOp{static_cast<int64_t>(total), {}}};
                p2.span = span;
                p2.cfi = CfiOp{CfiKind::AllocStack, 0, 0, static_cast<int32_t>(total), true};
                emit(std::move(p2));
            }
        }
    }

    // Emit function epilogue + `ret` for `return`
    void emit_return(SourceSpan span) {
        if (fn->frame == fe::FrameMode::Auto) {
            if constexpr (std::is_same_v<Arch, arch::X86_64>) {
                using Reg = gen::x86_64::Reg;
                if (fn->frame_size > 0) {
                    MirInst<Arch> e0;
                    e0.mnemonic = "add";
                    e0.ops = {PhysRegOp<Arch>{Reg::RSP},
                              ImmOp{static_cast<int64_t>(fn->frame_size), {}}};
                    e0.span = span;
                    emit(std::move(e0));
                }
                MirInst<Arch> e1;
                e1.mnemonic = "pop";
                e1.ops = {PhysRegOp<Arch>{Reg::RBP}};
                e1.span = span;
                emit(std::move(e1));
            } else {
                using Reg = gen::aarch64::Reg;
                if (fn->frame_size > 0) {
                    MirInst<Arch> e0;
                    e0.mnemonic = "add";
                    e0.ops = {PhysRegOp<Arch>{Reg::SP}, PhysRegOp<Arch>{Reg::SP},
                              ImmOp{static_cast<int64_t>(fn->frame_size), {}}};
                    e0.span = span;
                    emit(std::move(e0));
                }
                MemOp<Arch> post;
                post.base = Reg::SP;
                post.disp = 16;
                post.post_index = true;
                MirInst<Arch> e1;
                e1.mnemonic = "ldp";
                e1.ops = {PhysRegOp<Arch>{Reg::X29}, PhysRegOp<Arch>{Reg::X30}, post};
                e1.span = span;
                emit(std::move(e1));
            }
        }
        MirInst<Arch> r;
        r.mnemonic = "ret";
        r.span = span;
        emit(std::move(r));
    }

    // Emit conditional jump if `cond` is FALSE (for `if`/`while` lowering).
    void emit_branch_if_false(fe::ExprId cond_id, std::string_view false_lbl, SourceSpan span) {
        const auto& en = ast.exprs[cond_id];

        // Flag-only condition: `if carry { ... }`
        if (auto* id = std::get_if<fe::IdentExpr>(&en.kind)) {
            if (id->name == "carry") {
                MirInst<Arch> j;
                j.mnemonic = std::is_same_v<Arch, arch::X86_64> ? "jnc" : "b.cc";
                j.ops = {LabelOp{false_lbl, BlockId::invalid()}};
                j.span = span;
                emit(std::move(j));
                return;
            }
        }

        auto* bin = std::get_if<fe::BinaryExpr>(&en.kind);
        if (!bin) {
            diag.error(gen::diag_id(gen::DiagCode::E0013), span,
                       "structured control-flow condition must be a simple comparison or 'carry'");
            return;
        }

        // Convert LHS/RHS expressions into MIR operands
        auto expr_to_op = [&](fe::ExprId eid) -> std::optional<MirOperand<Arch>> {
            const auto& e = ast.exprs[eid];
            if (auto* id = std::get_if<fe::IdentExpr>(&e.kind)) {
                if (const auto* rb = lookup_reg(id->name)) {
                    if (rb->is_vreg) return MirOperand<Arch>{VRegOp{rb->vreg, 64}};
                    return MirOperand<Arch>{PhysRegOp<Arch>{rb->phys}};
                }
                if (auto pr = Arch::parse_reg(id->name)) {
                    return MirOperand<Arch>{PhysRegOp<Arch>{*pr}};
                }
            }
            auto iv = ct.eval_int(eid);
            if (iv.has_value()) return MirOperand<Arch>{ImmOp{*iv, {}}};
            return std::nullopt;
        };

        auto lhs = expr_to_op(bin->lhs);
        auto rhs = expr_to_op(bin->rhs);
        if (!lhs.has_value() || !rhs.has_value()) {
            diag.error(gen::diag_id(gen::DiagCode::E0013), span,
                       "structured condition operands must be registers or compile-time constants");
            return;
        }

        bool rhs_is_zero = std::holds_alternative<ImmOp>(*rhs) && std::get<ImmOp>(*rhs).value == 0;

        if constexpr (std::is_same_v<Arch, arch::X86_64>) {
            if (rhs_is_zero && (bin->op == fe::BinaryOp::Eq || bin->op == fe::BinaryOp::Ne) &&
                std::holds_alternative<PhysRegOp<Arch>>(*lhs)) {
                MirInst<Arch> tst;
                tst.mnemonic = "test";
                tst.ops = {*lhs, *lhs};
                tst.span = span;
                emit(std::move(tst));
            } else {
                MirInst<Arch> cmp;
                cmp.mnemonic = "cmp";
                cmp.ops = {*lhs, *rhs};
                cmp.span = span;
                emit(std::move(cmp));
            }
            // Jump on NEGATED condition!
            std::string_view jcc = "jne";
            switch (bin->op) {
                case fe::BinaryOp::Eq: jcc = "jne"; break;
                case fe::BinaryOp::Ne: jcc = "je"; break;
                case fe::BinaryOp::Lt:
                case fe::BinaryOp::LtS: jcc = "jge"; break;
                case fe::BinaryOp::Le:
                case fe::BinaryOp::LeS: jcc = "jg"; break;
                case fe::BinaryOp::Gt:
                case fe::BinaryOp::GtS: jcc = "jle"; break;
                case fe::BinaryOp::Ge:
                case fe::BinaryOp::GeS: jcc = "jl"; break;
                case fe::BinaryOp::LtU: jcc = "jae"; break;
                case fe::BinaryOp::LeU: jcc = "ja"; break;
                case fe::BinaryOp::GtU: jcc = "jbe"; break;
                case fe::BinaryOp::GeU: jcc = "jb"; break;
                default: break;
            }
            MirInst<Arch> j;
            j.mnemonic = jcc;
            j.ops = {LabelOp{false_lbl, BlockId::invalid()}};
            j.span = span;
            emit(std::move(j));
        } else {
            if (rhs_is_zero && (bin->op == fe::BinaryOp::Eq || bin->op == fe::BinaryOp::Ne)) {
                MirInst<Arch> cb;
                cb.mnemonic = (bin->op == fe::BinaryOp::Eq) ? "cbnz" : "cbz";
                cb.ops = {*lhs, LabelOp{false_lbl, BlockId::invalid()}};
                cb.span = span;
                emit(std::move(cb));
                return;
            }
            MirInst<Arch> cmp;
            cmp.mnemonic = "cmp";
            cmp.ops = {*lhs, *rhs};
            cmp.span = span;
            emit(std::move(cmp));
            std::string_view bcc = "b.ne";
            switch (bin->op) {
                case fe::BinaryOp::Eq: bcc = "b.ne"; break;
                case fe::BinaryOp::Ne: bcc = "b.eq"; break;
                case fe::BinaryOp::Lt:
                case fe::BinaryOp::LtS: bcc = "b.ge"; break;
                case fe::BinaryOp::Le:
                case fe::BinaryOp::LeS: bcc = "b.gt"; break;
                case fe::BinaryOp::Gt:
                case fe::BinaryOp::GtS: bcc = "b.le"; break;
                case fe::BinaryOp::Ge:
                case fe::BinaryOp::GeS: bcc = "b.lt"; break;
                case fe::BinaryOp::LtU: bcc = "b.hs"; break;
                case fe::BinaryOp::LeU: bcc = "b.hi"; break;
                case fe::BinaryOp::GtU: bcc = "b.ls"; break;
                case fe::BinaryOp::GeU: bcc = "b.lo"; break;
                default: break;
            }
            MirInst<Arch> j;
            j.mnemonic = bcc;
            j.ops = {LabelOp{false_lbl, BlockId::invalid()}};
            j.span = span;
            emit(std::move(j));
        }
    }

    // Lower semantic pseudo-instructions (`zero`, `br.zero`, `save`, `restore`, `atomic.add`, ...)
    bool try_lower_pseudo(const fe::InstStmt& is, SourceSpan span) {
        if (!Arch::is_pseudo_op(is.mnemonic)) return false;
        auto raw_ops = ast.operand_lists.get(is.operands);
        std::vector<MirOperand<Arch>> ops;
        for (fe::OperandId oid : raw_ops) {
            auto o = lower_operand(oid);
            if (!o.has_value()) return true;
            ops.push_back(std::move(*o));
        }

        if constexpr (std::is_same_v<Arch, arch::X86_64>) {
            if (is.mnemonic == "zero" && ops.size() == 1) {
                if (auto* pr = std::get_if<PhysRegOp<Arch>>(&ops[0])) {
                    auto r32 = Arch::subreg(pr->reg, 32).value_or(pr->reg);
                    MirInst<Arch> mi;
                    mi.mnemonic = "xor";
                    mi.ops = {PhysRegOp<Arch>{r32}, PhysRegOp<Arch>{r32}};
                    mi.span = span;
                    emit(std::move(mi));
                    return true;
                }
                if (auto* vr = std::get_if<VRegOp>(&ops[0])) {
                    VRegOp v32{vr->id, 32};
                    MirInst<Arch> mi;
                    mi.mnemonic = "xor";
                    mi.ops = {v32, v32};
                    mi.span = span;
                    emit(std::move(mi));
                    return true;
                }
            }
            if (is.mnemonic == "zero.noflags" && ops.size() == 1) {
                if (auto* pr = std::get_if<PhysRegOp<Arch>>(&ops[0])) {
                    auto r32 = Arch::subreg(pr->reg, 32).value_or(pr->reg);
                    MirInst<Arch> mi;
                    mi.mnemonic = "mov";
                    mi.ops = {PhysRegOp<Arch>{r32}, ImmOp{0, {}}};
                    mi.span = span;
                    emit(std::move(mi));
                    return true;
                }
                if (auto* vr = std::get_if<VRegOp>(&ops[0])) {
                    MirInst<Arch> mi;
                    mi.mnemonic = "mov";
                    mi.ops = {VRegOp{vr->id, 32}, ImmOp{0, {}}};
                    mi.span = span;
                    emit(std::move(mi));
                    return true;
                }
            }
            if ((is.mnemonic == "br.zero" || is.mnemonic == "br.nonzero") && ops.size() == 2) {
                MirInst<Arch> t;
                t.mnemonic = "test";
                t.ops = {ops[0], ops[0]};
                t.span = span;
                emit(std::move(t));
                MirInst<Arch> j;
                j.mnemonic = (is.mnemonic == "br.zero") ? "jz" : "jnz";
                j.ops = {ops[1]};
                j.span = span;
                emit(std::move(j));
                return true;
            }
            if ((is.mnemonic == "br.eq" || is.mnemonic == "br.ne") && ops.size() == 3) {
                MirInst<Arch> c;
                c.mnemonic = "cmp";
                c.ops = {ops[0], ops[1]};
                c.span = span;
                emit(std::move(c));
                MirInst<Arch> j;
                j.mnemonic = (is.mnemonic == "br.eq") ? "je" : "jne";
                j.ops = {ops[2]};
                j.span = span;
                emit(std::move(j));
                return true;
            }
            if (is.mnemonic == "add.checked" && ops.size() == 3) {
                MirInst<Arch> a;
                a.mnemonic = "add";
                a.ops = {ops[0], ops[1]};
                a.span = span;
                emit(std::move(a));
                MirInst<Arch> j;
                j.mnemonic = "jo";
                j.ops = {ops[2]};
                j.span = span;
                emit(std::move(j));
                return true;
            }
            if (is.mnemonic == "save") {
                for (const auto& op : ops) {
                    MirInst<Arch> p;
                    p.mnemonic = "push";
                    p.ops = {op};
                    p.span = span;
                    emit(std::move(p));
                }
                return true;
            }
            if (is.mnemonic == "restore") {
                for (auto it = ops.rbegin(); it != ops.rend(); ++it) {
                    MirInst<Arch> p;
                    p.mnemonic = "pop";
                    p.ops = {*it};
                    p.span = span;
                    emit(std::move(p));
                }
                return true;
            }
            if (is.mnemonic == "swap" && ops.size() == 2) {
                MirInst<Arch> x;
                x.mnemonic = "xchg";
                x.ops = {ops[0], ops[1]};
                x.span = span;
                emit(std::move(x));
                return true;
            }
            if ((is.mnemonic == "atomic.add" || is.mnemonic == "atomic.sub") && ops.size() == 2) {
                MirInst<Arch> a;
                bool is32 = false;
                if (auto* m = std::get_if<MemOp<Arch>>(&ops[0]); m && m->width_bytes == 4) is32 = true;
                if (is.mnemonic == "atomic.add") a.mnemonic = is32 ? "lock_add32" : "lock_add";
                else a.mnemonic = "lock_sub";
                a.ops = {ops[0], ops[1]};
                a.span = span;
                a.is_pseudo_atomic = true;
                emit(std::move(a));
                return true;
            }
            if ((is.mnemonic == "atomic.load" || is.mnemonic == "atomic.store") && ops.size() == 2) {
                MirInst<Arch> m;
                m.mnemonic = "mov";
                m.ops = {ops[0], ops[1]};
                m.span = span;
                m.is_pseudo_atomic = true;
                emit(std::move(m));
                return true;
            }
        } else {
            using Reg = gen::aarch64::Reg;
            if ((is.mnemonic == "zero" || is.mnemonic == "zero.noflags") && ops.size() == 1) {
                if (auto* pr = std::get_if<PhysRegOp<Arch>>(&ops[0])) {
                    Reg zr = (Arch::reg_info(pr->reg).bits == 32) ? Reg::WZR : Reg::XZR;
                    MirInst<Arch> m;
                    m.mnemonic = "mov";
                    m.ops = {ops[0], PhysRegOp<Arch>{zr}};
                    m.span = span;
                    emit(std::move(m));
                    return true;
                }
                if (auto* vr = std::get_if<VRegOp>(&ops[0])) {
                    Reg zr = (vr->bits == 32) ? Reg::WZR : Reg::XZR;
                    MirInst<Arch> m;
                    m.mnemonic = "mov";
                    m.ops = {ops[0], PhysRegOp<Arch>{zr}};
                    m.span = span;
                    emit(std::move(m));
                    return true;
                }
            }
            if ((is.mnemonic == "br.zero" || is.mnemonic == "br.nonzero") && ops.size() == 2) {
                MirInst<Arch> j;
                j.mnemonic = (is.mnemonic == "br.zero") ? "cbz" : "cbnz";
                j.ops = {ops[0], ops[1]};
                j.span = span;
                emit(std::move(j));
                return true;
            }
            if ((is.mnemonic == "br.eq" || is.mnemonic == "br.ne") && ops.size() == 3) {
                MirInst<Arch> c;
                c.mnemonic = "cmp";
                c.ops = {ops[0], ops[1]};
                c.span = span;
                emit(std::move(c));
                MirInst<Arch> j;
                j.mnemonic = (is.mnemonic == "br.eq") ? "b.eq" : "b.ne";
                j.ops = {ops[2]};
                j.span = span;
                emit(std::move(j));
                return true;
            }
            if (is.mnemonic == "add.checked" && ops.size() == 3) {
                MirInst<Arch> a;
                a.mnemonic = "adds";
                a.ops = {ops[0], ops[0], ops[1]};
                a.span = span;
                emit(std::move(a));
                MirInst<Arch> j;
                j.mnemonic = "b.vs";
                j.ops = {ops[2]};
                j.span = span;
                emit(std::move(j));
                return true;
            }
            if (is.mnemonic == "save") {
                for (std::size_t i = 0; i < ops.size(); i += 2) {
                    MirOperand<Arch> r0 = ops[i];
                    MirOperand<Arch> r1 = (i + 1 < ops.size()) ? ops[i + 1]
                                                               : MirOperand<Arch>{PhysRegOp<Arch>{Reg::XZR}};
                    MemOp<Arch> pre;
                    pre.base = Reg::SP;
                    pre.disp = -16;
                    pre.pre_index = true;
                    MirInst<Arch> stp;
                    stp.mnemonic = "stp";
                    stp.ops = {r0, r1, pre};
                    stp.span = span;
                    emit(std::move(stp));
                }
                return true;
            }
            if (is.mnemonic == "restore") {
                std::size_t pairs = (ops.size() + 1) / 2;
                for (std::size_t p = pairs; p-- > 0;) {
                    std::size_t i = p * 2;
                    MirOperand<Arch> r0 = ops[i];
                    MirOperand<Arch> r1 = (i + 1 < ops.size()) ? ops[i + 1]
                                                               : MirOperand<Arch>{PhysRegOp<Arch>{Reg::XZR}};
                    MemOp<Arch> post;
                    post.base = Reg::SP;
                    post.disp = 16;
                    post.post_index = true;
                    MirInst<Arch> ldp;
                    ldp.mnemonic = "ldp";
                    ldp.ops = {r0, r1, post};
                    ldp.span = span;
                    emit(std::move(ldp));
                }
                return true;
            }
            if (is.mnemonic == "atomic.load" && ops.size() == 2) {
                MirInst<Arch> a;
                a.mnemonic = "ldar";
                a.ops = {ops[0], ops[1]};
                a.span = span;
                a.is_pseudo_atomic = true;
                emit(std::move(a));
                return true;
            }
            if (is.mnemonic == "atomic.store" && ops.size() == 2) {
                MirInst<Arch> a;
                a.mnemonic = "stlr";
                a.ops = {ops[1], ops[0]};
                a.span = span;
                a.is_pseudo_atomic = true;
                emit(std::move(a));
                return true;
            }
            if (is.mnemonic == "atomic.add" && ops.size() == 2) {
                // `atomic.add [addr], reg` -> `ldaddal reg, xzr, [addr]`
                MirInst<Arch> a;
                a.mnemonic = "ldaddal";
                a.ops = {ops[1], PhysRegOp<Arch>{Reg::XZR}, ops[0]};
                a.span = span;
                a.is_pseudo_atomic = true;
                emit(std::move(a));
                return true;
            }
        }
        return false;
    }

    // Lower a typed or raw `call` statement (including parallel-move cycle resolution!)
    void lower_call(const fe::CallStmt& cs, SourceSpan span) {
        const sema::HirFn* callee_fn = hir.find_fn(cs.callee);
        gen::AbiKind call_abi = callee_fn ? callee_fn->abi : fn->abi;
        const auto& abi = gen::abi_desc(call_abi);

        // Emit parallel argument moves if typed call `call f(a0, a1, ...)`
        if (cs.has_arg_list) {
            auto arg_ops = ast.operand_lists.get(cs.args);
            struct MovePair {
                typename Arch::Reg dst;
                MirOperand<Arch> src;
            };
            std::vector<MovePair> moves;
            for (std::size_t i = 0; i < arg_ops.size(); ++i) {
                auto src = lower_operand(arg_ops[i]);
                if (!src.has_value()) continue;
                typename Arch::Reg dst{};
                if (callee_fn && i < callee_fn->params.size() && !callee_fn->params[i].reg.empty()) {
                    dst = Arch::parse_reg(callee_fn->params[i].reg)
                              .value_or(static_cast<typename Arch::Reg>(abi.int_args[i]));
                } else if (i < abi.int_arg_count) {
                    dst = static_cast<typename Arch::Reg>(abi.int_args[i]);
                } else {
                    continue;
                }
                if (auto* pr = std::get_if<PhysRegOp<Arch>>(&*src); pr && pr->reg == dst) {
                    continue;  // no-op self move
                }
                moves.push_back(MovePair{dst, *src});
            }

            // General topological parallel-move scheduler: handles chains (`call f(rax, rdi)`),
            // memory operands reading arg regs (`call f(rax, [rdi+8])`), 2-cycles (`xchg`), and
            // arbitrary k-cycles (breaking cycles via caller-saved scratch R11 / X16).
            auto op_reads_unit = [](const MirOperand<Arch>& op, arch::UnitMask u) -> bool {
                if (auto* pr = std::get_if<PhysRegOp<Arch>>(&op)) {
                    return Arch::reg_unit_mask(pr->reg).intersects(u);
                }
                if (auto* m = std::get_if<MemOp<Arch>>(&op)) {
                    if (m->base.has_value() && Arch::reg_unit_mask(*m->base).intersects(u)) {
                        return true;
                    }
                    if (m->index.has_value() && Arch::reg_unit_mask(*m->index).intersects(u)) {
                        return true;
                    }
                }
                return false;
            };
            auto replace_src_unit = [](MirOperand<Arch>& op, arch::UnitMask u,
                                       typename Arch::Reg repl) {
                if (auto* pr = std::get_if<PhysRegOp<Arch>>(&op)) {
                    if (Arch::reg_unit_mask(pr->reg).intersects(u)) {
                        uint16_t bits = Arch::reg_info(pr->reg).bits;
                        pr->reg = Arch::subreg(repl, bits).value_or(repl);
                    }
                } else if (auto* m = std::get_if<MemOp<Arch>>(&op)) {
                    if (m->base.has_value() && Arch::reg_unit_mask(*m->base).intersects(u)) {
                        m->base = repl;
                    }
                    if (m->index.has_value() && Arch::reg_unit_mask(*m->index).intersects(u)) {
                        m->index = repl;
                    }
                }
            };

            std::vector<bool> done(moves.size(), false);
            std::size_t remaining = moves.size();

            while (remaining > 0) {
                // 1. Emit any move whose destination is not read by any other pending move's source.
                bool progress = false;
                for (std::size_t i = 0; i < moves.size(); ++i) {
                    if (done[i]) continue;
                    arch::UnitMask dst_u = Arch::reg_unit_mask(moves[i].dst);
                    bool blocked = false;
                    for (std::size_t j = 0; j < moves.size(); ++j) {
                        if (done[j] || j == i) continue;
                        if (op_reads_unit(moves[j].src, dst_u)) {
                            blocked = true;
                            break;
                        }
                    }
                    if (!blocked) {
                        MirInst<Arch> mv;
                        mv.mnemonic = "mov";
                        mv.ops = {PhysRegOp<Arch>{moves[i].dst}, moves[i].src};
                        mv.span = span;
                        emit(std::move(mv));
                        done[i] = true;
                        --remaining;
                        progress = true;
                    }
                }
                if (progress) continue;

                // 2. Fast path on x86-64: pure 2-cycle with no external readers -> single `xchg`.
                bool broke = false;
                if constexpr (std::is_same_v<Arch, arch::X86_64>) {
                    for (std::size_t i = 0; i < moves.size() && !broke; ++i) {
                        if (done[i]) continue;
                        auto* si = std::get_if<PhysRegOp<Arch>>(&moves[i].src);
                        if (!si) continue;
                        for (std::size_t j = i + 1; j < moves.size(); ++j) {
                            if (done[j]) continue;
                            auto* sj = std::get_if<PhysRegOp<Arch>>(&moves[j].src);
                            if (!sj || si->reg != moves[j].dst || sj->reg != moves[i].dst) continue;
                            arch::UnitMask ui = Arch::reg_unit_mask(moves[i].dst);
                            arch::UnitMask uj = Arch::reg_unit_mask(moves[j].dst);
                            bool other_reads = false;
                            for (std::size_t k = 0; k < moves.size(); ++k) {
                                if (done[k] || k == i || k == j) continue;
                                if (op_reads_unit(moves[k].src, ui) ||
                                    op_reads_unit(moves[k].src, uj)) {
                                    other_reads = true;
                                    break;
                                }
                            }
                            if (!other_reads) {
                                MirInst<Arch> x;
                                x.mnemonic = "xchg";
                                x.ops = {PhysRegOp<Arch>{moves[i].dst},
                                         PhysRegOp<Arch>{moves[j].dst}};
                                x.span = span;
                                emit(std::move(x));
                                done[i] = done[j] = true;
                                remaining -= 2;
                                broke = true;
                                break;
                            }
                        }
                    }
                }
                if (broke) continue;

                // 3. General cycle breaker: save one pending move's dst into ABI scratch (R11/X16),
                // rewrite all remaining references to that dst to read scratch, and emit the move.
                typename Arch::Reg scratch{};
                if constexpr (std::is_same_v<Arch, arch::X86_64>) {
                    scratch = gen::x86_64::Reg::R11;
                } else {
                    scratch = gen::aarch64::Reg::X16;
                }
                for (std::size_t i = 0; i < moves.size(); ++i) {
                    if (done[i]) continue;
                    arch::UnitMask dst_u = Arch::reg_unit_mask(moves[i].dst);
                    MirInst<Arch> save_s;
                    save_s.mnemonic = "mov";
                    save_s.ops = {PhysRegOp<Arch>{scratch}, PhysRegOp<Arch>{moves[i].dst}};
                    save_s.span = span;
                    emit(std::move(save_s));

                    for (std::size_t j = 0; j < moves.size(); ++j) {
                        if (done[j] || j == i) continue;
                        replace_src_unit(moves[j].src, dst_u, scratch);
                    }

                    MirInst<Arch> mv;
                    mv.mnemonic = "mov";
                    mv.ops = {PhysRegOp<Arch>{moves[i].dst}, moves[i].src};
                    mv.span = span;
                    emit(std::move(mv));
                    done[i] = true;
                    --remaining;
                    break;
                }
            }
        }

        // Emit actual machine call (`call` on x86-64, `bl` on aarch64)
        MirInst<Arch> ci;
        ci.mnemonic = std::is_same_v<Arch, arch::X86_64> ? "call" : "bl";
        ci.ops = {LabelOp{cs.callee, BlockId::invalid()}};
        ci.span = span;

        CallMeta cm;
        cm.is_typed_call = cs.has_arg_list;
        cm.callee = std::string(cs.callee);
        cm.callee_abi = call_abi;
        cm.ignore_result = cs.ignore_result;
        cm.clobber_mask = abi_caller_saved_mask(call_abi);
        cm.clobber_flags = 0xFF;
        if (callee_fn) {
            if (!callee_fn->clobbers.empty()) {
                arch::UnitMask custom_clob;
                uint8_t custom_flags = 0;
                for (const auto& cl : callee_fn->clobbers) {
                    if (cl == "caller_saved") {
                        custom_clob |= abi_caller_saved_mask(call_abi);
                        custom_flags = 0xFF;
                    } else if (cl == "flags") {
                        custom_flags = 0xFF;
                    } else if (auto pr = Arch::parse_reg(cl)) {
                        custom_clob |= Arch::reg_write_mask(*pr);
                    }
                }
                cm.clobber_mask |= custom_clob;
                cm.clobber_flags |= custom_flags;
            }
            cm.must_check = callee_fn->must_check;
            cm.returns_owned = hir.types.is_owned(callee_fn->ret_type);
            if (!callee_fn->params.empty() && hir.types.is_consume(callee_fn->params[0].type)) {
                cm.consumes_arg0 = true;
            }
            if (!callee_fn->acquires_lock.empty()) {
                cm.acquires_lock_id = fn->intern_lock(mod->intern_str(callee_fn->acquires_lock));
            }
            if (!callee_fn->releases_lock.empty()) {
                cm.releases_lock_id = fn->intern_lock(mod->intern_str(callee_fn->releases_lock));
            }
            if (!callee_fn->requires_lock.empty()) {
                cm.requires_lock_id = fn->intern_lock(mod->intern_str(callee_fn->requires_lock));
            }
            if (callee_fn->fails_pred.is_valid()) {
                cm.fails_kind = "eq0";
                const auto& fp = ast.exprs[callee_fn->fails_pred].kind;
                if (auto* id = std::get_if<fe::IdentExpr>(&fp); id && id->name == "carry") {
                    cm.fails_kind = "carry";
                } else if (auto* b = std::get_if<fe::BinaryExpr>(&fp)) {
                    if (b->op == fe::BinaryOp::LtS || b->op == fe::BinaryOp::Lt) {
                        cm.fails_kind = "lt0";
                    } else if (b->op == fe::BinaryOp::Eq) {
                        auto rv = ct.eval_int(b->rhs);
                        if (rv.has_value() && *rv == -1) cm.fails_kind = "eq_neg1";
                    }
                }
            }
        }
        // If `else .error` is provided, we immediately emit the check, satisfying must_check!
        if (!cs.else_label.empty()) cm.ignore_result = true;

        if (cm.must_check && !cm.ignore_result) fn->has_must_check = true;
        if (cm.returns_owned || cm.consumes_arg0) fn->has_ownership = true;
        if (cm.fails_kind == "eq0" && !cm.must_check && !cm.ignore_result) {
            fn->has_refinement = true;
        }

        const std::string_view fails_kind = cm.fails_kind;
        if (cm.returns_owned) ci.marks_owned_def = true;
        if (cm.consumes_arg0) ci.marks_owned_consume = true;
        ci.call_meta = fn->add_call_meta(std::move(cm));
        emit(ci);

        // Optional `else .error` automatic failure branch!
        if (!cs.else_label.empty()) {
            typename Arch::Reg ret_r = static_cast<typename Arch::Reg>(abi.int_rets[0]);
            if constexpr (std::is_same_v<Arch, arch::X86_64>) {
                if (fails_kind == "carry") {
                    MirInst<Arch> j;
                    j.mnemonic = "jc";
                    j.ops = {LabelOp{cs.else_label, BlockId::invalid()}};
                    j.span = span;
                    emit(j);
                } else if (fails_kind == "lt0") {
                    MirInst<Arch> c;
                    c.mnemonic = "cmp";
                    c.ops = {PhysRegOp<Arch>{ret_r}, ImmOp{0, {}}};
                    c.span = span;
                    emit(c);
                    MirInst<Arch> j;
                    j.mnemonic = "jl";
                    j.ops = {LabelOp{cs.else_label, BlockId::invalid()}};
                    j.span = span;
                    emit(j);
                } else if (fails_kind == "eq_neg1") {
                    MirInst<Arch> c;
                    c.mnemonic = "cmp";
                    c.ops = {PhysRegOp<Arch>{ret_r}, ImmOp{-1, {}}};
                    c.span = span;
                    emit(c);
                    MirInst<Arch> j;
                    j.mnemonic = "je";
                    j.ops = {LabelOp{cs.else_label, BlockId::invalid()}};
                    j.span = span;
                    emit(j);
                } else {
                    MirInst<Arch> t;
                    t.mnemonic = "test";
                    t.ops = {PhysRegOp<Arch>{ret_r}, PhysRegOp<Arch>{ret_r}};
                    t.span = span;
                    emit(t);
                    MirInst<Arch> j;
                    j.mnemonic = "jz";
                    j.ops = {LabelOp{cs.else_label, BlockId::invalid()}};
                    j.span = span;
                    emit(j);
                }
            } else {
                if (fails_kind == "carry") {
                    MirInst<Arch> j;
                    j.mnemonic = "b.cs";
                    j.ops = {LabelOp{cs.else_label, BlockId::invalid()}};
                    j.span = span;
                    emit(j);
                } else if (fails_kind == "lt0") {
                    MirInst<Arch> c;
                    c.mnemonic = "cmp";
                    c.ops = {PhysRegOp<Arch>{ret_r}, ImmOp{0, {}}};
                    c.span = span;
                    emit(c);
                    MirInst<Arch> j;
                    j.mnemonic = "b.lt";
                    j.ops = {LabelOp{cs.else_label, BlockId::invalid()}};
                    j.span = span;
                    emit(j);
                } else if (fails_kind == "eq_neg1") {
                    MirInst<Arch> c;
                    c.mnemonic = "adds";
                    c.ops = {PhysRegOp<Arch>{gen::aarch64::Reg::XZR}, PhysRegOp<Arch>{ret_r},
                             ImmOp{1, {}}};
                    c.span = span;
                    emit(c);
                    MirInst<Arch> j;
                    j.mnemonic = "b.eq";
                    j.ops = {LabelOp{cs.else_label, BlockId::invalid()}};
                    j.span = span;
                    emit(j);
                } else {
                    MirInst<Arch> cb;
                    cb.mnemonic = "cbz";
                    cb.ops = {PhysRegOp<Arch>{ret_r}, LabelOp{cs.else_label, BlockId::invalid()}};
                    cb.span = span;
                    emit(cb);
                }
            }
        }

        // Optional `-> binding` binds return register in current lexical scope!
        if (!cs.result_reg.empty()) {
            typename Arch::Reg ret_r = static_cast<typename Arch::Reg>(abi.int_rets[0]);
            sema::TypeId rty = callee_fn ? callee_fn->ret_type : hir.types.ty_u64;
            bind_reg(RegBinding<Arch>{std::string(cs.result_reg), rty, false, ret_r,
                                      VRegId::invalid(), span});
        }
    }

    // Lower a sequence of statements
    void lower_stmts(std::span<const fe::StmtId> stmts) {
        for (fe::StmtId sid : stmts) {
            lower_stmt(sid);
        }
    }

    void lower_stmt(fe::StmtId sid) {
        const auto& sn = ast.stmts[sid];
        match(
            sn.kind,
            [&](const fe::LabelStmt& s) {
                start_block(s.name);
            },
            [&](const fe::RegDeclStmt& s) {
                sema::TypeId ty = s.type.is_valid() ? ct.resolve_type_expr(s.type, hir.types)
                                                    : hir.types.ty_u64;
                if (s.is_auto) {
                    VRegId vid{static_cast<uint32_t>(fn->vregs.size())};
                    VRegDesc vd;
                    vd.id = vid;
                    vd.name = std::string(s.name);
                    vd.reg_class = s.auto_class;
                    vd.span = sn.span;
                    for (auto ex : s.excludes) {
                        if (auto pr = Arch::parse_reg(ex)) vd.excluded_units |= Arch::reg_unit_mask(*pr);
                    }
                    fn->vregs.push_back(vd);
                    bind_reg(RegBinding<Arch>{std::string(s.name), ty, true, {}, vid, sn.span});
                } else {
                    auto pr = Arch::parse_reg(s.phys_reg);
                    if (!pr.has_value()) {
                        diag.error(gen::diag_id(gen::DiagCode::E0300), sn.span,
                                   std::format("unknown physical register '{}' for target {}",
                                               s.phys_reg, Arch::kName));
                        return;
                    }
                    bind_reg(RegBinding<Arch>{std::string(s.name), ty, false, *pr,
                                              VRegId::invalid(), sn.span});
                }
            },
            [&](const fe::LocalDeclStmt& s) {
                if (fn->frame != fe::FrameMode::Auto) {
                    diag.error(gen::diag_id(gen::DiagCode::E0406), sn.span,
                               std::format("local variable '{}' requires frame(auto)", s.name));
                    return;
                }
                // Locals are pre-allocated before prologue; nothing extra to emit here.
            },
            [&](const fe::ScopeStmt& s) {
                reg_scopes.emplace_back();
                lower_stmts(ast.stmt_lists.get(s.body));
                reg_scopes.pop_back();
            },
            [&](const fe::ReturnStmt&) { emit_return(sn.span); },
            [&](const fe::CallStmt& s) { lower_call(s, sn.span); },
            [&](const fe::IfStmt& s) {
                std::string_view else_lbl = fresh_label("else");
                std::string_view end_lbl = fresh_label("endif");
                bool has_else = !s.else_body.empty();
                emit_branch_if_false(s.cond, has_else ? else_lbl : end_lbl, sn.span);

                if (s.hint == fe::BranchHint::Unlikely) {
                    start_block(fresh_label("then"), /*is_cold=*/true);
                }
                reg_scopes.emplace_back();
                lower_stmts(ast.stmt_lists.get(s.then_body));
                reg_scopes.pop_back();

                if (has_else) {
                    MirInst<Arch> jmp;
                    jmp.mnemonic = std::is_same_v<Arch, arch::X86_64> ? "jmp" : "b";
                    jmp.ops = {LabelOp{end_lbl, BlockId::invalid()}};
                    jmp.span = sn.span;
                    emit(jmp);

                    start_block(else_lbl, s.hint == fe::BranchHint::Likely);
                    reg_scopes.emplace_back();
                    lower_stmts(ast.stmt_lists.get(s.else_body));
                    reg_scopes.pop_back();
                }
                start_block(end_lbl);
            },
            [&](const fe::WhileStmt& s) {
                std::string_view head = fresh_label("while");
                std::string_view end = fresh_label("endwhile");
                start_block(head);
                emit_branch_if_false(s.cond, end, sn.span);

                loop_stack.emplace_back(end, head);
                reg_scopes.emplace_back();
                lower_stmts(ast.stmt_lists.get(s.body));
                reg_scopes.pop_back();
                loop_stack.pop_back();

                MirInst<Arch> back;
                back.mnemonic = std::is_same_v<Arch, arch::X86_64> ? "jmp" : "b";
                back.ops = {LabelOp{head, BlockId::invalid()}};
                back.span = sn.span;
                emit(back);
                start_block(end);
            },
            [&](const fe::LoopStmt& s) {
                std::string_view head = fresh_label("loop");
                std::string_view end = fresh_label("endloop");
                start_block(head);

                loop_stack.emplace_back(end, head);
                reg_scopes.emplace_back();
                lower_stmts(ast.stmt_lists.get(s.body));
                reg_scopes.pop_back();
                loop_stack.pop_back();

                MirInst<Arch> back;
                back.mnemonic = std::is_same_v<Arch, arch::X86_64> ? "jmp" : "b";
                back.ops = {LabelOp{head, BlockId::invalid()}};
                back.span = sn.span;
                emit(back);
                start_block(end);
            },
            [&](const fe::BreakStmt&) {
                if (!loop_stack.empty()) {
                    MirInst<Arch> j;
                    j.mnemonic = std::is_same_v<Arch, arch::X86_64> ? "jmp" : "b";
                    j.ops = {LabelOp{loop_stack.back().first, BlockId::invalid()}};
                    j.span = sn.span;
                    emit(j);
                }
            },
            [&](const fe::ContinueStmt&) {
                if (!loop_stack.empty()) {
                    MirInst<Arch> j;
                    j.mnemonic = std::is_same_v<Arch, arch::X86_64> ? "jmp" : "b";
                    j.ops = {LabelOp{loop_stack.back().second, BlockId::invalid()}};
                    j.span = span_or(sn.span);
                    emit(j);
                }
            },
            [&](const fe::MatchStmt& s) {
                std::optional<MirOperand<Arch>> scrut;
                if (auto* id = std::get_if<fe::IdentExpr>(&ast.exprs[s.scrutinee].kind)) {
                    if (const auto* rb = lookup_reg(id->name)) {
                        scrut = rb->is_vreg ? MirOperand<Arch>{VRegOp{rb->vreg, 64}}
                                            : MirOperand<Arch>{PhysRegOp<Arch>{rb->phys}};
                    } else if (auto pr = Arch::parse_reg(id->name)) {
                        scrut = MirOperand<Arch>{PhysRegOp<Arch>{*pr}};
                    }
                }
                if (!scrut.has_value()) return;
                std::string_view end_lbl = fresh_label("endmatch");
                std::vector<std::pair<std::string_view, const fe::MatchArm*>> inline_arms;
                const fe::MatchArm* else_arm = nullptr;

                for (const auto& arm : s.arms) {
                    if (arm.is_else) { else_arm = &arm; continue; }
                    auto pv = ct.eval_int(arm.pattern);
                    if (!pv.has_value()) continue;
                    std::string_view target = !arm.jump_label.empty()
                                                  ? arm.jump_label
                                                  : fresh_label("arm");
                    if (arm.jump_label.empty()) inline_arms.emplace_back(target, &arm);

                    MirInst<Arch> c;
                    c.mnemonic = "cmp";
                    c.ops = {*scrut, ImmOp{*pv, {}}};
                    c.span = arm.span;
                    emit(c);

                    MirInst<Arch> j;
                    j.mnemonic = std::is_same_v<Arch, arch::X86_64> ? "je" : "b.eq";
                    j.ops = {LabelOp{target, BlockId::invalid()}};
                    j.span = arm.span;
                    emit(j);
                }
                if (else_arm) {
                    if (!else_arm->jump_label.empty()) {
                        MirInst<Arch> j;
                        j.mnemonic = std::is_same_v<Arch, arch::X86_64> ? "jmp" : "b";
                        j.ops = {LabelOp{else_arm->jump_label, BlockId::invalid()}};
                        j.span = else_arm->span;
                        emit(j);
                    } else {
                        lower_stmts(ast.stmt_lists.get(else_arm->body));
                        MirInst<Arch> j;
                        j.mnemonic = std::is_same_v<Arch, arch::X86_64> ? "jmp" : "b";
                        j.ops = {LabelOp{end_lbl, BlockId::invalid()}};
                        j.span = else_arm->span;
                        emit(j);
                    }
                }
                for (const auto& [lbl, arm] : inline_arms) {
                    start_block(lbl);
                    lower_stmts(ast.stmt_lists.get(arm->body));
                    MirInst<Arch> j;
                    j.mnemonic = std::is_same_v<Arch, arch::X86_64> ? "jmp" : "b";
                    j.ops = {LabelOp{end_lbl, BlockId::invalid()}};
                    j.span = arm->span;
                    emit(j);
                }
                if (!inline_arms.empty() || (else_arm && else_arm->jump_label.empty())) {
                    start_block(end_lbl);
                }
            },
            [&](const fe::UncheckedStmt& s) {
                uint8_t prev = cur_unchecked;
                std::vector<std::string> names;
                for (auto c : s.checks) names.emplace_back(c);
                cur_unchecked |= parse_unchecked_list(names);
                lower_stmts(ast.stmt_lists.get(s.body));
                cur_unchecked = prev;
            },
            [&](const fe::RawAsmStmt& s) {
                bool prev = cur_raw_asm;
                cur_raw_asm = true;
                lower_stmts(ast.stmt_lists.get(s.body));
                cur_raw_asm = prev;
            },
            [&](const fe::OptimizeStmt& s) {
                bool prev = cur_optimize;
                cur_optimize = true;
                fn->has_optimize_blocks = true;
                lower_stmts(ast.stmt_lists.get(s.body));
                cur_optimize = prev;
            },
            [&](const fe::AssignSugarStmt& s) {
                auto d = lower_operand(s.dst);
                auto r = lower_operand(s.rhs);
                if (!d.has_value() || !r.has_value()) return;
                MirInst<Arch> mi;
                mi.span = sn.span;
                if constexpr (std::is_same_v<Arch, arch::X86_64>) {
                    switch (s.op) {
                        case fe::AssignOp::Set: mi.mnemonic = "mov"; break;
                        case fe::AssignOp::Add: mi.mnemonic = "add"; break;
                        case fe::AssignOp::Sub: mi.mnemonic = "sub"; break;
                        case fe::AssignOp::BitAnd: mi.mnemonic = "and"; break;
                        case fe::AssignOp::BitOr: mi.mnemonic = "or"; break;
                        case fe::AssignOp::BitXor: mi.mnemonic = "xor"; break;
                    }
                    mi.ops = {*d, *r};
                } else {
                    if (s.op == fe::AssignOp::Set) {
                        mi.mnemonic = "mov";
                        mi.ops = {*d, *r};
                    } else {
                        switch (s.op) {
                            case fe::AssignOp::Add: mi.mnemonic = "add"; break;
                            case fe::AssignOp::Sub: mi.mnemonic = "sub"; break;
                            case fe::AssignOp::BitAnd: mi.mnemonic = "and"; break;
                            case fe::AssignOp::BitOr: mi.mnemonic = "orr"; break;
                            case fe::AssignOp::BitXor: mi.mnemonic = "eor"; break;
                            default: mi.mnemonic = "mov"; break;
                        }
                        mi.ops = {*d, *d, *r};
                    }
                }
                emit(std::move(mi));
            },
            [&](const fe::InstStmt& s) {
                if (try_lower_pseudo(s, sn.span)) return;

                MirInst<Arch> mi;
                mi.mnemonic = s.mnemonic;
                mi.span = sn.span;
                if (!s.flag_out.empty()) {
                    mi.flag_out_id = fn->intern_flag(s.flag_out);
                }

                auto raw_ops = ast.operand_lists.get(s.operands);
                for (std::size_t i = 0; i < raw_ops.size(); ++i) {
                    // Check if first operand is a bound CPU flag handle (`je cmp_flags, .lbl`)!
                    if (i == 0 && fn->has_flag_handles) {
                        if (auto* rs = std::get_if<fe::RegOrSymOp>(&ast.operands[raw_ops[0]].kind);
                            rs && rs->subreg.empty()) {
                            if (uint16_t fid = fn->find_flag(rs->name); fid != kNoId) {
                                mi.flag_in_id = fid;
                                continue;
                            }
                        }
                    }
                    std::string_view bind_name;
                    auto op = lower_operand(raw_ops[i], &bind_name);
                    if (!op.has_value()) return;
                    if (!bind_name.empty() && i > 0 && mi.use_binding.empty()) {
                        mi.use_binding = bind_name;
                    }
                    if (mi.ops.size() >= mir::SmallOps<MirOperand<Arch>, 4>::kCapacity) {
                        diag.error(gen::diag_id(gen::DiagCode::E0700), sn.span,
                                   std::format("instruction '{}' has too many operands (max {})",
                                               s.mnemonic,
                                               mir::SmallOps<MirOperand<Arch>, 4>::kCapacity));
                        return;
                    }
                    mi.ops.push_back(*op);
                }

                // Propagate macro clobber effects attached during sema macro expansion!
                if (!hir.stmt_macro_effects.empty()) {
                    if (auto it = hir.stmt_macro_effects.find(sid.raw);
                        it != hir.stmt_macro_effects.end()) {
                        for (const auto& cl : it->second.clobbers) {
                            if (cl == "caller_saved") {
                                mi.extra_clobbers |= abi_caller_saved_mask(fn->abi);
                                mi.extra_flag_clobbers = 0xFF;
                            } else if (cl == "flags") {
                                mi.extra_flag_clobbers = 0xFF;
                            } else if (auto pr = Arch::parse_reg(cl)) {
                                mi.extra_clobbers |= Arch::reg_write_mask(*pr);
                            }
                        }
                    }
                }

                check_mem_width(mi);
                emit(mi);
            },
            [](const auto&) {});
    }

    static SourceSpan span_or(SourceSpan s) noexcept { return s; }

    // Pre-scan function body for `local` declarations so `frame(auto)` knows exact frame size.
    void prescan_locals(std::span<const fe::StmtId> stmts, uint32_t& offset_cursor) {
        for (fe::StmtId sid : stmts) {
            const auto& sn = ast.stmts[sid];
            if (auto* ld = std::get_if<fe::LocalDeclStmt>(&sn.kind)) {
                sema::TypeId ty = ct.resolve_type_expr(ld->type, hir.types);
                uint32_t sz = static_cast<uint32_t>(std::max<uint64_t>(1, hir.types.size_of(ty)));
                uint32_t al = static_cast<uint32_t>(std::max<uint64_t>(1, hir.types.align_of(ty)));
                if (ld->align_expr.is_valid()) {
                    auto ae = ct.eval_int(ld->align_expr);
                    if (ae.has_value() && *ae > 0) al = std::max(al, static_cast<uint32_t>(*ae));
                }
                int32_t rbp_off = 0;
                if constexpr (std::is_same_v<Arch, arch::AArch64>) {
                    // On AArch64, align slot start BEFORE adding size so [sp + start] is `al`-aligned.
                    uint32_t start = static_cast<uint32_t>(sema::align_up(offset_cursor, al));
                    offset_cursor = start + sz;
                    rbp_off = static_cast<int32_t>(start);
                } else {
                    // On x86-64, slot starts at [rbp - offset_cursor], so aligning after +sz aligns start.
                    offset_cursor = static_cast<uint32_t>(sema::align_up(offset_cursor + sz, al));
                    rbp_off = -static_cast<int32_t>(offset_cursor);
                }
                fn->locals.push_back(LocalSlot{std::string(ld->name), ty, rbp_off, sz, al, sn.span});
            } else if (auto* sc = std::get_if<fe::ScopeStmt>(&sn.kind)) {
                prescan_locals(ast.stmt_lists.get(sc->body), offset_cursor);
            } else if (auto* ifs = std::get_if<fe::IfStmt>(&sn.kind)) {
                prescan_locals(ast.stmt_lists.get(ifs->then_body), offset_cursor);
                prescan_locals(ast.stmt_lists.get(ifs->else_body), offset_cursor);
            } else if (auto* ws = std::get_if<fe::WhileStmt>(&sn.kind)) {
                prescan_locals(ast.stmt_lists.get(ws->body), offset_cursor);
            } else if (auto* ls = std::get_if<fe::LoopStmt>(&sn.kind)) {
                prescan_locals(ast.stmt_lists.get(ls->body), offset_cursor);
            } else if (auto* ms = std::get_if<fe::MatchStmt>(&sn.kind)) {
                for (const auto& arm : ms->arms) {
                    prescan_locals(ast.stmt_lists.get(arm.body), offset_cursor);
                }
            } else if (auto* us = std::get_if<fe::UncheckedStmt>(&sn.kind)) {
                prescan_locals(ast.stmt_lists.get(us->body), offset_cursor);
            } else if (auto* os = std::get_if<fe::OptimizeStmt>(&sn.kind)) {
                prescan_locals(ast.stmt_lists.get(os->body), offset_cursor);
            } else if (auto* rs = std::get_if<fe::RawAsmStmt>(&sn.kind)) {
                prescan_locals(ast.stmt_lists.get(rs->body), offset_cursor);
            }
        }
    }
};

}  // namespace detail

template <arch::TargetArch Arch>
[[nodiscard]] Result<MirModule<Arch>> lower_hir_to_mir(
    const fe::AstContext& ast, sema::HirModule& hir, DiagEngine& diag) {
    MirModule<Arch> mod;
    mod.target = hir.target;

    // Copy materialized statics into MIR data items
    for (const auto& s : hir.statics) {
        MirDataItem di;
        di.name = s.name;
        di.section = s.section;
        di.is_pub = s.is_pub;
        di.is_mut = s.is_mut;
        di.align = static_cast<uint32_t>(std::max<uint64_t>(1, hir.types.align_of(s.type)));
        di.bytes = s.data;
        di.relocs = s.relocs;
        di.span = s.span;
        mod.data_items.push_back(std::move(di));
    }

    // Lower functions
    for (const auto& hf : hir.functions) {
        MirFunc<Arch> mf;
        mf.name = hf.name;
        mf.is_pub = hf.is_pub;
        mf.is_extern = hf.is_extern;
        mf.abi = hf.abi;
        mf.frame = hf.frame;
        mf.optimize = hf.optimize;
        mf.unchecked_mask = hf.unchecked.empty() ? uint8_t{CHK_NONE}
                                                 : parse_unchecked_list(hf.unchecked);
        mf.returns_owned = hir.types.is_owned(hf.ret_type);
        if (!hf.acquires_lock.empty()) {
            mf.acquires_lock_id = mf.intern_lock(mod.intern_str(hf.acquires_lock));
        }
        if (!hf.releases_lock.empty()) {
            mf.releases_lock_id = mf.intern_lock(mod.intern_str(hf.releases_lock));
        }
        if (!hf.requires_lock.empty()) {
            mf.requires_lock_id = mf.intern_lock(mod.intern_str(hf.requires_lock));
        }
        mf.span = hf.span;

        if (!hf.has_body) {
            mod.functions.push_back(std::move(mf));
            continue;
        }

        detail::LowerState<Arch> st(ast, hir, diag, &mod);
        st.fn = &mf;
        st.reg_scopes.emplace_back();

        const auto& abi = gen::abi_desc(hf.abi);
        // Mark SP, FP, LR, and all ABI parameters as live on entry
        mf.entry_live_units |= Arch::reg_unit_mask(Arch::kStackPtr);
        mf.entry_live_units |= Arch::reg_unit_mask(Arch::kFramePtr);
        if constexpr (std::is_same_v<Arch, arch::AArch64>) {
            mf.entry_live_units |= Arch::reg_unit_mask(gen::aarch64::Reg::X30);
        }
        for (uint8_t i = 0; i < abi.callee_saved_count; ++i) {
            mf.entry_live_units |=
                Arch::reg_unit_mask(static_cast<typename Arch::Reg>(abi.callee_saved[i]));
        }

        for (std::size_t i = 0; i < hf.params.size(); ++i) {
            const auto& p = hf.params[i];
            typename Arch::Reg pr{};
            if (!p.reg.empty()) {
                auto parsed = Arch::parse_reg(p.reg);
                if (!parsed.has_value()) {
                    diag.error(gen::diag_id(gen::DiagCode::E0300), p.span,
                               std::format("unknown parameter register '{}'", p.reg));
                    continue;
                }
                pr = *parsed;
            } else if (i < abi.int_arg_count) {
                pr = static_cast<typename Arch::Reg>(abi.int_args[i]);
            } else {
                continue;
            }
            mf.entry_live_units |= Arch::reg_unit_mask(pr);
            st.bind_reg(detail::RegBinding<Arch>{p.name, p.type, false, pr, VRegId::invalid(), p.span});
        }

        uint32_t local_cursor = 0;
        if (mf.frame == fe::FrameMode::Auto) {
            st.prescan_locals(hf.body, local_cursor);
            mf.frame_size = local_cursor;
        }

        st.start_block(mod.intern_str(mf.name));
        st.emit_prologue(hf.span);
        st.lower_stmts(hf.body);

        // On AArch64, rewrite local slot base from X29 to SP (so positive uimm12 offsets work cleanly!)
        if constexpr (std::is_same_v<Arch, arch::AArch64>) {
            for (auto& blk : mf.blocks) {
                for (auto& inst : blk.insts) {
                    for (auto& op : inst.ops) {
                        if (auto* m = std::get_if<MemOp<Arch>>(&op); m && m->local_idx != kNoId) {
                            m->base = gen::aarch64::Reg::SP;
                        }
                    }
                }
            }
        }

        mod.functions.push_back(std::move(mf));
    }

    // Lower custom-context handlers (`handler op_foo in PythonVM`)
    for (const auto& hh : hir.handlers) {
        MirFunc<Arch> mf;
        mf.name = hh.name;
        mf.is_pub = hh.is_pub;
        mf.is_handler = true;
        mf.context_name = hh.context_name;
        mf.abi = hir.target.default_abi;
        mf.unchecked_mask = hh.unchecked.empty() ? uint8_t{CHK_NONE}
                                                 : parse_unchecked_list(hh.unchecked);
        mf.span = hh.span;

        detail::LowerState<Arch> st(ast, hir, diag, &mod);
        st.fn = &mf;
        st.reg_scopes.emplace_back();
        mf.entry_live_units |= Arch::reg_unit_mask(Arch::kStackPtr);

        if (auto it = hir.contexts.find(hh.context_name); it != hir.contexts.end()) {
            const auto& ctx = it->second;
            mf.allowed_exits = ctx.exits;
            for (const auto& b : ctx.bindings) {
                if (auto pr = Arch::parse_reg(b.reg)) {
                    mf.entry_live_units |= Arch::reg_unit_mask(*pr);
                    if (b.is_pinned) mf.pinned_units |= Arch::reg_unit_mask(*pr);
                    st.bind_reg(detail::RegBinding<Arch>{b.name, b.type, false, *pr,
                                                         VRegId::invalid(), hh.span});
                }
            }
        }

        st.start_block(mod.intern_str(mf.name));
        st.lower_stmts(hh.body);
        mod.functions.push_back(std::move(mf));
    }

    if (diag.has_errors()) return unexpected(DiagError{0});
    return mod;
}

}  // namespace aw::mir
