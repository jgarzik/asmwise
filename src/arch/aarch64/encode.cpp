#include "arch/aarch64/encode.hpp"

#include "core/overloaded.hpp"
#include "diag_table.hpp"

#include <format>

namespace aw::arch::aarch64 {

namespace {

using gen::aarch64::EncFmt;
using gen::aarch64::InstDesc;
using gen::aarch64::OpClass;
using gen::aarch64::Reg;
using gen::aarch64::RegBank;

bool match_operand(OpClass cls, const mir::MirOperand<AArch64>& op) noexcept {
    if (cls == OpClass::None) return false;
    return match(
        op,
        [&](const mir::PhysRegOp<AArch64>& pr) -> bool {
            const auto& info = AArch64::reg_info(pr.reg);
            switch (cls) {
                case OpClass::x:
                    return (info.bank == RegBank::Gpr || info.bank == RegBank::Zero) &&
                           info.bits == 64;
                case OpClass::w:
                    return (info.bank == RegBank::Gpr || info.bank == RegBank::Zero) &&
                           info.bits == 32;
                case OpClass::xsp:
                    return (info.bank == RegBank::Gpr || info.bank == RegBank::Sp) &&
                           info.bits == 64;
                case OpClass::wsp:
                    return (info.bank == RegBank::Gpr || info.bank == RegBank::Sp) &&
                           info.bits == 32;
                case OpClass::d:
                    return info.bank == RegBank::Fp64;
                case OpClass::s:
                    return info.bank == RegBank::Fp32;
                default:
                    return false;
            }
        },
        [&](const mir::MemOp<AArch64>&) -> bool { return cls == OpClass::mem; },
        [&](const mir::ImmOp& im) -> bool {
            if (!im.symbol.empty()) {
                return cls == OpClass::rel21 || cls == OpClass::rel26 || cls == OpClass::rel19 ||
                       cls == OpClass::imm12;
            }
            switch (cls) {
                case OpClass::imm6: return fits_unsigned<6>(static_cast<uint64_t>(im.value));
                case OpClass::imm12: return fits_unsigned<12>(static_cast<uint64_t>(im.value));
                case OpClass::imm16: return fits_unsigned<16>(static_cast<uint64_t>(im.value));
                case OpClass::rel19:
                case OpClass::rel21:
                case OpClass::rel26: return true;
                default: return false;
            }
        },
        [&](const mir::LabelOp&) -> bool {
            return cls == OpClass::rel19 || cls == OpClass::rel21 || cls == OpClass::rel26;
        },
        [&](const mir::ShiftOp&) -> bool { return cls == OpClass::lsl; },
        [&](const mir::CondOp&) -> bool { return cls == OpClass::cond; },
        [](const auto&) -> bool { return false; });
}

uint32_t reg_hw(const mir::MirOperand<AArch64>& op) noexcept {
    return AArch64::reg_info(std::get<mir::PhysRegOp<AArch64>>(op).reg).hw_id & 31u;
}

}  // namespace

Result<EncodeOutput> encode_inst(const mir::MirInst<AArch64>& inst, DiagEngine& diag,
                                 std::optional<int64_t> local_disp) {
    // Handle `stp`/`ldp` pre/post-indexed forms seamlessly via table keys `stp_pre`/`ldp_post`,
    // and reject unsupported pre/post-indexed addressing modes rather than silently ignoring them.
    std::string_view lookup_mn = inst.mnemonic;
    for (std::size_t oi = 0; oi < inst.ops.size(); ++oi) {
        if (auto* m = std::get_if<mir::MemOp<AArch64>>(&inst.ops[oi])) {
            if (m->pre_index || m->post_index) {
                if (oi == 2 && inst.ops.size() == 3 && inst.mnemonic == "stp" && m->pre_index &&
                    !m->post_index) {
                    lookup_mn = "stp_pre";
                } else if (oi == 2 && inst.ops.size() == 3 && inst.mnemonic == "ldp" &&
                           m->post_index && !m->pre_index) {
                    lookup_mn = "ldp_post";
                } else {
                    return unexpected(diag.error(
                        gen::diag_id(gen::DiagCode::E0700), inst.span,
                        std::format("unsupported pre/post-indexed memory operand on aarch64 '{}'",
                                    inst.mnemonic)));
                }
            }
        }
    }

    auto cands = AArch64::lookup_mnemonic(lookup_mn);
    if (cands.empty()) {
        return unexpected(diag.error(
            gen::diag_id(gen::DiagCode::E0700), inst.span,
            std::format("unknown aarch64 mnemonic '{}'", inst.mnemonic)));
    }

    const InstDesc* matched = nullptr;
    for (const auto& d : cands) {
        if (d.op_count != inst.ops.size()) continue;
        bool ok = true;
        for (uint8_t i = 0; i < d.op_count; ++i) {
            if (!match_operand(d.ops[i], inst.ops[i])) { ok = false; break; }
        }
        if (ok) { matched = &d; break; }
    }
    // Allow 2-operand `movz/movk/movn x, imm16` (omitting `lsl #0`)
    if (!matched && (lookup_mn == "movz" || lookup_mn == "movk" || lookup_mn == "movn") &&
        inst.ops.size() == 2) {
        for (const auto& d : cands) {
            if (d.fmt == EncFmt::MOV_WIDE &&
                match_operand(d.ops[0], inst.ops[0]) &&
                match_operand(d.ops[1], inst.ops[1])) {
                matched = &d;
                break;
            }
        }
    }

    if (!matched) {
        return unexpected(diag.error(
            gen::diag_id(gen::DiagCode::E0700), inst.span,
            std::format("no aarch64 encoding for '{}' with {} operand(s)",
                        inst.mnemonic, inst.ops.size())));
    }

    uint32_t word = matched->base_word;
    SmallArray<EncodedReloc, 2> relocs;

    switch (matched->fmt) {
        case EncFmt::SYS_FIXED:
            break;

        case EncFmt::SYS_IMM16: {
            uint32_t imm = static_cast<uint32_t>(std::get<mir::ImmOp>(inst.ops[0]).value) & 0xFFFFu;
            word |= (imm << 5);
            break;
        }

        case EncFmt::DP_3REG: {
            uint32_t rd = reg_hw(inst.ops[0]);
            uint32_t rn = reg_hw(inst.ops[1]);
            uint32_t rm = reg_hw(inst.ops[2]);
            word |= rd | (rn << 5) | (rm << 16);
            break;
        }

        case EncFmt::DP_4REG: {
            uint32_t rd = reg_hw(inst.ops[0]);
            uint32_t rn = reg_hw(inst.ops[1]);
            uint32_t rm = reg_hw(inst.ops[2]);
            uint32_t ra = reg_hw(inst.ops[3]);
            word |= rd | (rn << 5) | (ra << 10) | (rm << 16);
            break;
        }

        case EncFmt::DP_2REG: {
            uint32_t rd = reg_hw(inst.ops[0]);
            uint32_t rn = reg_hw(inst.ops[1]);
            word |= rd | (rn << 5);
            break;
        }

        case EncFmt::DP_MOV_REG:
        case EncFmt::DP_MVN: {
            uint32_t rd = reg_hw(inst.ops[0]);
            uint32_t rm = reg_hw(inst.ops[1]);
            word |= rd | (rm << 16);
            break;
        }

        case EncFmt::DP_MOV_SP: {
            uint32_t rd = reg_hw(inst.ops[0]);
            uint32_t rn = reg_hw(inst.ops[1]);
            word |= rd | (rn << 5);
            break;
        }

        case EncFmt::DP_2REG_IMM12: {
            uint32_t rd = reg_hw(inst.ops[0]);
            uint32_t rn = reg_hw(inst.ops[1]);
            const auto& im = std::get<mir::ImmOp>(inst.ops[2]);
            uint32_t imm12 = static_cast<uint32_t>(im.value) & 0xFFFu;
            word |= rd | (rn << 5) | (imm12 << 10);
            if (!im.symbol.empty()) {
                relocs.push_back(EncodedReloc{0, RelocKind::AddAbsLo12, im.symbol, im.value});
            }
            break;
        }

        case EncFmt::CMP_IMM12: {
            uint32_t rn = reg_hw(inst.ops[0]);
            uint32_t imm12 = static_cast<uint32_t>(std::get<mir::ImmOp>(inst.ops[1]).value) & 0xFFFu;
            word |= (rn << 5) | (imm12 << 10);
            break;
        }

        case EncFmt::CMP_REG: {
            uint32_t rn = reg_hw(inst.ops[0]);
            uint32_t rm = reg_hw(inst.ops[1]);
            word |= (rn << 5) | (rm << 16);
            break;
        }

        case EncFmt::MOV_WIDE: {
            uint32_t rd = reg_hw(inst.ops[0]);
            uint32_t imm16 = static_cast<uint32_t>(std::get<mir::ImmOp>(inst.ops[1]).value) & 0xFFFFu;
            uint32_t hw = 0;
            if (inst.ops.size() == 3) {
                hw = (std::get<mir::ShiftOp>(inst.ops[2]).amount / 16u) & 3u;
            }
            word |= rd | (imm16 << 5) | (hw << 21);
            break;
        }

        case EncFmt::SHIFT_LSL64: {
            uint32_t rd = reg_hw(inst.ops[0]);
            uint32_t rn = reg_hw(inst.ops[1]);
            uint32_t sh = static_cast<uint32_t>(std::get<mir::ImmOp>(inst.ops[2]).value) & 63u;
            uint32_t immr = (64u - sh) & 63u;
            uint32_t imms = (63u - sh) & 63u;
            word |= rd | (rn << 5) | (imms << 10) | (immr << 16);
            break;
        }

        case EncFmt::SHIFT_LSR64:
        case EncFmt::SHIFT_ASR64: {
            uint32_t rd = reg_hw(inst.ops[0]);
            uint32_t rn = reg_hw(inst.ops[1]);
            uint32_t immr = static_cast<uint32_t>(std::get<mir::ImmOp>(inst.ops[2]).value) & 63u;
            word |= rd | (rn << 5) | (immr << 16);
            break;
        }

        case EncFmt::CSEL: {
            uint32_t rd = reg_hw(inst.ops[0]);
            uint32_t rn = reg_hw(inst.ops[1]);
            uint32_t rm = reg_hw(inst.ops[2]);
            uint32_t cond = std::get<mir::CondOp>(inst.ops[3]).code & 15u;
            word |= rd | (rn << 5) | (cond << 12) | (rm << 16);
            break;
        }

        case EncFmt::ADR_21: {
            uint32_t rd = reg_hw(inst.ops[0]);
            word |= rd;
            if (auto* lbl = std::get_if<mir::LabelOp>(&inst.ops[1])) {
                if (local_disp.has_value() && inst.mnemonic == "adr") {
                    uint32_t imm = static_cast<uint32_t>(*local_disp);
                    word |= ((imm & 3u) << 29) | (((imm >> 2) & 0x7FFFFu) << 5);
                } else {
                    relocs.push_back(EncodedReloc{0, RelocKind::AdrPrelPgHi21, lbl->name, 0});
                }
            } else if (auto* im = std::get_if<mir::ImmOp>(&inst.ops[1]); im && !im->symbol.empty()) {
                relocs.push_back(EncodedReloc{0, RelocKind::AdrPrelPgHi21, im->symbol, im->value});
            }
            break;
        }

        case EncFmt::LDST_UOFF64:
        case EncFmt::LDST_UOFF32:
        case EncFmt::LDST_UOFF16:
        case EncFmt::LDST_UOFF8: {
            uint32_t rt = reg_hw(inst.ops[0]);
            const auto& m = std::get<mir::MemOp<AArch64>>(inst.ops[1]);
            uint32_t rn = m.base.has_value() ? (AArch64::reg_info(*m.base).hw_id & 31u) : 31u;
            uint32_t shift = (matched->fmt == EncFmt::LDST_UOFF64) ? 3u
                           : (matched->fmt == EncFmt::LDST_UOFF32) ? 2u
                           : (matched->fmt == EncFmt::LDST_UOFF16) ? 1u : 0u;
            if (m.disp < 0 || (m.disp & ((1LL << shift) - 1)) != 0 ||
                !fits_unsigned<12>(static_cast<uint64_t>(m.disp >> shift))) {
                return unexpected(diag.error(
                    gen::diag_id(gen::DiagCode::E0701), inst.span,
                    std::format("aarch64 load/store offset {} out of scaled uimm12 range", m.disp)));
            }
            uint32_t uimm12 = static_cast<uint32_t>(m.disp >> shift) & 0xFFFu;
            word |= rt | (rn << 5) | (uimm12 << 10);
            break;
        }

        case EncFmt::LDST_PAIR64: {
            uint32_t rt = reg_hw(inst.ops[0]);
            uint32_t rt2 = reg_hw(inst.ops[1]);
            const auto& m = std::get<mir::MemOp<AArch64>>(inst.ops[2]);
            uint32_t rn = m.base.has_value() ? (AArch64::reg_info(*m.base).hw_id & 31u) : 31u;
            if ((m.disp & 7) != 0 || !fits_signed<7>(m.disp / 8)) {
                return unexpected(diag.error(
                    gen::diag_id(gen::DiagCode::E0701), inst.span,
                    std::format("aarch64 ldp/stp offset {} out of scaled simm7 range", m.disp)));
            }
            uint32_t imm7 = static_cast<uint32_t>(m.disp / 8) & 0x7Fu;
            word |= rt | (rn << 5) | (rt2 << 10) | (imm7 << 15);
            break;
        }

        case EncFmt::LDST_EXCL_LD: {
            uint32_t rt = reg_hw(inst.ops[0]);
            const auto& m = std::get<mir::MemOp<AArch64>>(inst.ops[1]);
            uint32_t rn = m.base.has_value() ? (AArch64::reg_info(*m.base).hw_id & 31u) : 31u;
            word |= rt | (rn << 5);
            break;
        }

        case EncFmt::LSE_ATOMIC: {
            uint32_t rs = reg_hw(inst.ops[0]);
            uint32_t rt = reg_hw(inst.ops[1]);
            const auto& m = std::get<mir::MemOp<AArch64>>(inst.ops[2]);
            uint32_t rn = m.base.has_value() ? (AArch64::reg_info(*m.base).hw_id & 31u) : 31u;
            word |= rt | (rn << 5) | (rs << 16);
            break;
        }

        case EncFmt::BRANCH_26: {
            if (local_disp.has_value()) {
                int64_t words = *local_disp / 4;
                if (!fits_signed<26>(words)) {
                    return unexpected(diag.error(gen::diag_id(gen::DiagCode::E0701), inst.span,
                                                 "aarch64 branch target out of 26-bit range"));
                }
                word |= static_cast<uint32_t>(words) & 0x03FFFFFFu;
            } else if (auto* lbl = std::get_if<mir::LabelOp>(&inst.ops[0])) {
                relocs.push_back(EncodedReloc{
                    0, inst.mnemonic == "bl" ? RelocKind::Call26 : RelocKind::Jump26, lbl->name, 0,
                });
            } else if (auto* im = std::get_if<mir::ImmOp>(&inst.ops[0]); im && !im->symbol.empty()) {
                relocs.push_back(EncodedReloc{
                    0, inst.mnemonic == "bl" ? RelocKind::Call26 : RelocKind::Jump26,
                    im->symbol, im->value,
                });
            }
            break;
        }

        case EncFmt::BRANCH_COND_19: {
            if (local_disp.has_value()) {
                int64_t words = *local_disp / 4;
                if (!fits_signed<19>(words)) {
                    return unexpected(diag.error(gen::diag_id(gen::DiagCode::E0701), inst.span,
                                                 "aarch64 conditional branch out of 19-bit range"));
                }
                word |= (static_cast<uint32_t>(words) & 0x7FFFFu) << 5;
            } else if (auto* lbl = std::get_if<mir::LabelOp>(&inst.ops[0])) {
                relocs.push_back(EncodedReloc{0, RelocKind::CondBr19, lbl->name, 0});
            } else if (auto* im = std::get_if<mir::ImmOp>(&inst.ops[0]); im && !im->symbol.empty()) {
                relocs.push_back(EncodedReloc{0, RelocKind::CondBr19, im->symbol, im->value});
            }
            break;
        }

        case EncFmt::CBZ_19: {
            uint32_t rt = reg_hw(inst.ops[0]);
            word |= rt;
            if (local_disp.has_value()) {
                int64_t words = *local_disp / 4;
                if (!fits_signed<19>(words)) {
                    return unexpected(diag.error(gen::diag_id(gen::DiagCode::E0701), inst.span,
                                                 "aarch64 cbz/cbnz branch out of 19-bit range"));
                }
                word |= (static_cast<uint32_t>(words) & 0x7FFFFu) << 5;
            } else if (auto* lbl = std::get_if<mir::LabelOp>(&inst.ops[1])) {
                relocs.push_back(EncodedReloc{0, RelocKind::CondBr19, lbl->name, 0});
            } else if (auto* im = std::get_if<mir::ImmOp>(&inst.ops[1]); im && !im->symbol.empty()) {
                relocs.push_back(EncodedReloc{0, RelocKind::CondBr19, im->symbol, im->value});
            }
            break;
        }

        case EncFmt::BR_REG: {
            uint32_t rn = reg_hw(inst.ops[0]);
            word |= (rn << 5);
            break;
        }
    }

    EncodeOutput out;
    out.bytes.emit_u32_le(word);
    out.relocs = relocs;
    return out;
}

InstEffects compute_effects(const mir::MirInst<AArch64>& inst) {
    InstEffects eff;
    auto cands = AArch64::lookup_mnemonic(inst.mnemonic);
    const InstDesc* desc = nullptr;
    for (const auto& d : cands) {
        if (d.op_count == inst.ops.size()) {
            bool ok = true;
            for (uint8_t i = 0; i < d.op_count; ++i) {
                if (!match_operand(d.ops[i], inst.ops[i])) { ok = false; break; }
            }
            if (ok) { desc = &d; break; }
        }
    }
    if (!desc && !cands.empty()) desc = &cands[0];

    if (desc) {
        eff.flags_read = desc->flags_read;
        eff.flags_write = desc->flags_write;
        eff.flags_undef = desc->flags_undef;
        eff.stack_delta = desc->stack_delta;
        eff.flow = desc->flow;
        eff.mem_order = desc->mem_order;

        for (uint8_t i = 0; i < desc->imp_read_count; ++i) {
            eff.reads |= AArch64::reg_unit_mask(static_cast<Reg>(desc->imp_reads[i]));
        }
        for (uint8_t i = 0; i < desc->imp_write_count; ++i) {
            eff.writes |= AArch64::reg_write_mask(static_cast<Reg>(desc->imp_writes[i]));
        }
        for (uint8_t i = 0; i < desc->imp_clobber_count; ++i) {
            eff.clobbers |= AArch64::reg_write_mask(static_cast<Reg>(desc->imp_clobbers[i]));
        }

        // Track `sub sp, sp, #imm` / `add sp, sp, #imm` and pre/post-indexed SP pair ops!
        if ((inst.mnemonic == "sub" || inst.mnemonic == "add") && inst.ops.size() == 3) {
            auto* d0 = std::get_if<mir::PhysRegOp<AArch64>>(&inst.ops[0]);
            auto* s1 = std::get_if<mir::PhysRegOp<AArch64>>(&inst.ops[1]);
            auto* im = std::get_if<mir::ImmOp>(&inst.ops[2]);
            if (d0 && s1 && d0->reg == Reg::SP && s1->reg == Reg::SP) {
                if (im && im->symbol.empty()) {
                    eff.stack_delta = static_cast<int32_t>(
                        inst.mnemonic == "sub" ? -im->value : im->value);
                } else {
                    // `sub sp, sp, xN` / `add sp, sp, xN`: amount unknown statically.
                    eff.stack_dynamic = true;
                }
            }
        }
        // Pre/post-indexed loads & stores with SP writeback move the stack pointer.
        if (!inst.ops.empty() &&
            (inst.mnemonic == "stp" || inst.mnemonic == "ldp" ||
             inst.mnemonic == "str" || inst.mnemonic == "ldr")) {
            if (auto* m = std::get_if<mir::MemOp<AArch64>>(&inst.ops[inst.ops.size() - 1])) {
                if ((m->pre_index || m->post_index) && m->base.has_value() && *m->base == Reg::SP) {
                    eff.stack_delta = static_cast<int32_t>(m->disp);
                }
            }
        }

        for (std::size_t i = 0; i < inst.ops.size() && i < 4; ++i) {
            auto rw = desc->rw[i];
            match(
                inst.ops[i],
                [&](const mir::PhysRegOp<AArch64>& pr) {
                    if (rw == gen::OpRW::Read || rw == gen::OpRW::ReadWrite) {
                        eff.reads |= AArch64::reg_unit_mask(pr.reg);
                    }
                    if (rw == gen::OpRW::Write || rw == gen::OpRW::ReadWrite) {
                        eff.writes |= AArch64::reg_write_mask(pr.reg);
                    }
                },
                [&](const mir::MemOp<AArch64>& m) {
                    if (m.base.has_value()) eff.reads |= AArch64::reg_unit_mask(*m.base);
                    if (m.index.has_value()) eff.reads |= AArch64::reg_unit_mask(*m.index);
                    if (rw == gen::OpRW::Write || rw == gen::OpRW::ReadWrite) eff.mem_write = true;
                },
                [](const auto&) {});
        }
    }

    eff.clobbers |= inst.extra_clobbers;
    eff.flags_undef |= inst.extra_flag_clobbers;
    if (inst.call_meta != nullptr) {
        eff.clobbers |= inst.call_meta->clobber_mask;
        eff.flags_undef |= inst.call_meta->clobber_flags;
    }
    return eff;
}

std::string print_inst(const mir::MirInst<AArch64>& inst) {
    std::string out(inst.mnemonic);
    for (std::size_t i = 0; i < inst.ops.size(); ++i) {
        out += (i == 0) ? " " : ", ";
        match(
            inst.ops[i],
            [&](const mir::PhysRegOp<AArch64>& pr) { out += AArch64::reg_info(pr.reg).name; },
            [&](const mir::VRegOp& vr) { out += std::format("v{}", vr.id.raw); },
            [&](const mir::ImmOp& im) {
                if (!im.symbol.empty()) out += im.symbol;
                else out += std::format("#{}", im.value);
            },
            [&](const mir::MemOp<AArch64>& m) {
                std::string base = m.base.has_value()
                                       ? std::string(AArch64::reg_info(*m.base).name)
                                       : "sp";
                if (m.post_index) {
                    out += std::format("[{}], #{}", base, m.disp);
                } else if (m.disp != 0) {
                    out += std::format("[{}, #{}]{}", base, m.disp, m.pre_index ? "!" : "");
                } else {
                    out += std::format("[{}]", base);
                }
            },
            [&](const mir::LabelOp& l) { out += l.name; },
            [&](const mir::ShiftOp& sh) { out += std::format("lsl #{}", sh.amount); },
            [](const auto&) {});
    }
    return out;
}

std::string print_module(const mir::MirModule<AArch64>& mod) {
    std::string out = "// asmwise aarch64 listing (UAL syntax)\n";
    for (const auto& fn : mod.functions) {
        if (fn.is_extern) {
            out += std::format(".extern {}\n", fn.name);
            continue;
        }
        if (fn.is_pub) out += std::format(".globl {}\n", fn.name);
        out += std::format("{}:\n", fn.name);
        for (const auto& blk : fn.blocks) {
            if (!blk.label.empty() && blk.label != fn.name) {
                out += std::format("{}:\n", blk.label);
            }
            for (const auto& inst : blk.insts) {
                out += std::format("    {}\n", print_inst(inst));
            }
        }
    }
    return out;
}

}  // namespace aw::arch::aarch64
