#include "arch/x86_64/encode.hpp"

#include "core/overloaded.hpp"
#include "diag_table.hpp"

#include <format>

namespace aw::arch::x86_64 {

namespace {

using gen::x86_64::EncKind;
using gen::x86_64::InstDesc;
using gen::x86_64::OpClass;
using gen::x86_64::Reg;
using gen::x86_64::RegBank;

bool needs_spl_rex(Reg r) noexcept {
    return r == Reg::SPL || r == Reg::BPL || r == Reg::SIL || r == Reg::DIL;
}

bool match_operand(OpClass cls, const mir::MirOperand<X86_64>& op,
                   std::optional<int64_t> local_disp, bool prefer_short) noexcept {
    if (cls == OpClass::None) return false;
    return match(
        op,
        [&](const mir::PhysRegOp<X86_64>& pr) -> bool {
            const auto& info = X86_64::reg_info(pr.reg);
            switch (cls) {
                case OpClass::rax:
                    return pr.reg == Reg::RAX;
                case OpClass::r64:
                case OpClass::rm64:
                    return info.bank == RegBank::Gpr && info.bits == 64;
                case OpClass::r32:
                case OpClass::rm32:
                    return info.bank == RegBank::Gpr && info.bits == 32;
                case OpClass::r16:
                case OpClass::rm16:
                    return info.bank == RegBank::Gpr && info.bits == 16;
                case OpClass::r8:
                case OpClass::rm8:
                    return (info.bank == RegBank::Gpr || info.bank == RegBank::GprHigh8) &&
                           info.bits == 8;
                case OpClass::xmm:
                case OpClass::xmm_m64:
                case OpClass::xmm_m32:
                case OpClass::xmm_m128:
                    return info.bank == RegBank::Vec;
                case OpClass::cl:
                    return pr.reg == Reg::CL;
                default:
                    return false;
            }
        },
        [&](const mir::MemOp<X86_64>& m) -> bool {
            uint8_t w = m.width_bytes;
            switch (cls) {
                case OpClass::mem: return true;
                case OpClass::rm64: return w == 0 || w == 8;
                case OpClass::rm32: return w == 0 || w == 4;
                case OpClass::rm16: return w == 0 || w == 2;
                case OpClass::rm8:  return w == 0 || w == 1;
                case OpClass::xmm_m64: return w == 0 || w == 8;
                case OpClass::xmm_m32: return w == 0 || w == 4;
                case OpClass::xmm_m128: return w == 0 || w == 16;
                default: return false;
            }
        },
        [&](const mir::ImmOp& im) -> bool {
            if (!im.symbol.empty()) {
                // Symbolic immediates require an explicit relocation (`imm64` Abs64 or `rel32` PC32);
                // never match `imm32s`/`imm32` which would silently drop the relocation.
                return cls == OpClass::imm64 || cls == OpClass::rel32;
            }
            int64_t v = im.value;
            switch (cls) {
                case OpClass::imm8: return fits_unsigned<8>(static_cast<uint64_t>(v)) || fits_signed<8>(v);
                case OpClass::imm8s: return fits_signed<8>(v);
                case OpClass::imm16: return fits_unsigned<16>(static_cast<uint64_t>(v)) || fits_signed<16>(v);
                case OpClass::imm32: return fits_unsigned<32>(static_cast<uint64_t>(v)) || fits_signed<32>(v);
                case OpClass::imm32s: return fits_signed<32>(v);
                case OpClass::imm64: return true;
                case OpClass::rel8: return prefer_short && fits_signed<8>(v);
                case OpClass::rel32: return fits_signed<32>(v);
                default: return false;
            }
        },
        [&](const mir::LabelOp&) -> bool {
            if (cls == OpClass::rel8) {
                return prefer_short && local_disp.has_value() && fits_signed<8>(*local_disp);
            }
            return cls == OpClass::rel32;
        },
        [](const auto&) -> bool { return false; });
}

Result<void> emit_modrm_sib(ByteBuf& buf, uint8_t reg_field, const mir::MirOperand<X86_64>& rm_op,
                            uint8_t& rex, std::vector<EncodedReloc>& relocs,
                            uint8_t trailing_imm_bytes, SourceSpan span, DiagEngine& diag) {
    if (auto* pr = std::get_if<mir::PhysRegOp<X86_64>>(&rm_op)) {
        uint8_t hw = X86_64::reg_info(pr->reg).hw_id;
        if (hw >= 8) rex |= 0x41;  // REX.B
        if (needs_spl_rex(pr->reg)) rex |= 0x40;
        buf.emit_u8(static_cast<uint8_t>(0xC0u | ((reg_field & 7u) << 3) | (hw & 7u)));
        return {};
    }

    const auto& m = std::get<mir::MemOp<X86_64>>(rm_op);

    if (!fits_signed<32>(m.disp)) {
        return unexpected(diag.error(
            gen::diag_id(gen::DiagCode::E0701), span,
            std::format("x86-64 memory displacement {} exceeds signed 32-bit range", m.disp)));
    }
    if (m.index.has_value() && *m.index == Reg::RSP) {
        return unexpected(diag.error(
            gen::diag_id(gen::DiagCode::E0700), span,
            "rsp cannot be used as an x86-64 SIB index register"));
    }

    // RIP-relative symbol `[rip + sym]` or bare `[sym]`
    if (m.rip_rel || (!m.base.has_value() && !m.index.has_value() && !m.symbol.empty())) {
        buf.emit_u8(static_cast<uint8_t>(((reg_field & 7u) << 3) | 5u));
        uint32_t rel_off = static_cast<uint32_t>(buf.size());
        buf.emit_u32_le(0);
        relocs.push_back(EncodedReloc{
            rel_off, RelocKind::PC32, m.symbol, m.disp - 4 - trailing_imm_bytes,
        });
        return {};
    }

    // Pure displacement `[disp32]` (uses SIB mod=00 rm=4, index=4, base=5)
    if (!m.base.has_value() && !m.index.has_value()) {
        buf.emit_u8(static_cast<uint8_t>(((reg_field & 7u) << 3) | 4u));
        buf.emit_u8(0x25u);
        buf.emit_u32_le(static_cast<uint32_t>(m.disp));
        return {};
    }

    uint8_t base_hw = m.base.has_value() ? X86_64::reg_info(*m.base).hw_id : 5;
    if (m.base.has_value() && base_hw >= 8) rex |= 0x41;  // REX.B

    bool need_sib = m.index.has_value() || !m.base.has_value() || ((base_hw & 7u) == 4u);
    uint8_t idx_hw = 4;  // none
    if (m.index.has_value()) {
        idx_hw = X86_64::reg_info(*m.index).hw_id;
        if (idx_hw >= 8) rex |= 0x42;  // REX.X
    }
    uint8_t scale_bits = 0;
    if (m.scale == 2) scale_bits = 1;
    else if (m.scale == 4) scale_bits = 2;
    else if (m.scale == 8) scale_bits = 3;

    uint8_t mod = 0;
    bool force_disp8 = m.base.has_value() && ((base_hw & 7u) == 5u);
    if (!m.base.has_value()) {
        mod = 0;  // SIB with base=5 => disp32
    } else if (m.disp == 0 && !force_disp8 && m.symbol.empty()) {
        mod = 0;
    } else if (fits_signed<8>(m.disp) && m.symbol.empty()) {
        mod = 1;
    } else {
        mod = 2;
    }

    uint8_t rm_field = need_sib ? 4u : (base_hw & 7u);
    buf.emit_u8(static_cast<uint8_t>((mod << 6) | ((reg_field & 7u) << 3) | rm_field));
    if (need_sib) {
        buf.emit_u8(static_cast<uint8_t>((scale_bits << 6) | ((idx_hw & 7u) << 3) | (base_hw & 7u)));
    }
    if (mod == 1) {
        buf.emit_u8(static_cast<uint8_t>(m.disp & 0xFF));
    } else if (mod == 2 || !m.base.has_value()) {
        buf.emit_u32_le(static_cast<uint32_t>(m.disp));
    }
    return {};
}

}  // namespace

Result<EncodeOutput> encode_inst(const mir::MirInst<X86_64>& inst, DiagEngine& diag,
                                 std::optional<int64_t> local_disp, bool prefer_short) {
    auto candidates = X86_64::lookup_mnemonic(inst.mnemonic);
    if (candidates.empty()) {
        return unexpected(diag.error(
            gen::diag_id(gen::DiagCode::E0700), inst.span,
            std::format("unknown x86-64 mnemonic '{}'", inst.mnemonic)));
    }

    const InstDesc* matched = nullptr;
    for (const auto& desc : candidates) {
        if (desc.op_count != inst.ops.size()) continue;
        bool ok = true;
        for (uint8_t i = 0; i < desc.op_count; ++i) {
            if (!match_operand(desc.ops[i], inst.ops[i], local_disp, prefer_short)) {
                ok = false;
                break;
            }
        }
        if (ok) {
            matched = &desc;
            break;
        }
    }

    if (!matched) {
        return unexpected(diag.error(
            gen::diag_id(gen::DiagCode::E0700), inst.span,
            std::format("no x86-64 encoding for '{}' with {} operand(s)",
                        inst.mnemonic, inst.ops.size())));
    }

    uint8_t rex = matched->rex_w ? 0x48u : 0x00u;
    ByteBuf body;
    std::vector<EncodedReloc> relocs;

    auto emit_opcodes = [&](uint8_t reg_add = 0) {
        for (uint8_t i = 0; i < matched->opcode_len; ++i) {
            uint8_t b = matched->opcode[i];
            if (i + 1 == matched->opcode_len) b = static_cast<uint8_t>(b + reg_add);
            body.emit_u8(b);
        }
    };

    auto emit_imm = [&](const mir::MirOperand<X86_64>& op, uint8_t bits) {
        const auto& im = std::get<mir::ImmOp>(op);
        if (!im.symbol.empty() && bits == 64) {
            relocs.push_back(EncodedReloc{
                static_cast<uint32_t>(body.size()), RelocKind::Abs64, im.symbol, im.value,
            });
            body.emit_u64_le(0);
            return;
        }
        if (bits == 8) body.emit_u8(static_cast<uint8_t>(im.value & 0xFF));
        else if (bits == 16) body.emit_u16_le(static_cast<uint16_t>(im.value & 0xFFFF));
        else if (bits == 32) body.emit_u32_le(static_cast<uint32_t>(im.value));
        else if (bits == 64) body.emit_u64_le(static_cast<uint64_t>(im.value));
    };

    switch (matched->enc_kind) {
        case EncKind::ZO:
            emit_opcodes();
            break;

        case EncKind::O: {
            const auto& pr = std::get<mir::PhysRegOp<X86_64>>(inst.ops[0]);
            uint8_t hw = X86_64::reg_info(pr.reg).hw_id;
            if (hw >= 8) rex |= 0x41u;
            emit_opcodes(hw & 7u);
            if (matched->imm_bits > 0) emit_imm(inst.ops[1], matched->imm_bits);
            break;
        }

        case EncKind::MR: {
            const auto& reg_op = std::get<mir::PhysRegOp<X86_64>>(inst.ops[1]);
            uint8_t hw = X86_64::reg_info(reg_op.reg).hw_id;
            if (hw >= 8) rex |= 0x44u;  // REX.R
            if (needs_spl_rex(reg_op.reg)) rex |= 0x40u;
            emit_opcodes();
            if (auto r = emit_modrm_sib(body, hw & 7u, inst.ops[0], rex, relocs, 0, inst.span, diag);
                !r.has_value()) {
                return unexpected(r.error());
            }
            break;
        }

        case EncKind::RM: {
            const auto& reg_op = std::get<mir::PhysRegOp<X86_64>>(inst.ops[0]);
            uint8_t hw = X86_64::reg_info(reg_op.reg).hw_id;
            if (hw >= 8) rex |= 0x44u;  // REX.R
            if (needs_spl_rex(reg_op.reg)) rex |= 0x40u;
            emit_opcodes();
            if (auto r = emit_modrm_sib(body, hw & 7u, inst.ops[1], rex, relocs, 0, inst.span, diag);
                !r.has_value()) {
                return unexpected(r.error());
            }
            break;
        }

        case EncKind::MI: {
            emit_opcodes();
            uint8_t ext = static_cast<uint8_t>(matched->modrm_ext >= 0 ? matched->modrm_ext : 0);
            if (auto r = emit_modrm_sib(body, ext, inst.ops[0], rex, relocs,
                                        static_cast<uint8_t>(matched->imm_bits / 8),
                                        inst.span, diag);
                !r.has_value()) {
                return unexpected(r.error());
            }
            emit_imm(inst.ops[1], matched->imm_bits);
            break;
        }

        case EncKind::M:
        case EncKind::MC: {
            emit_opcodes();
            uint8_t ext = static_cast<uint8_t>(matched->modrm_ext >= 0 ? matched->modrm_ext : 0);
            if (auto r = emit_modrm_sib(body, ext, inst.ops[0], rex, relocs, 0, inst.span, diag);
                !r.has_value()) {
                return unexpected(r.error());
            }
            break;
        }

        case EncKind::RMI: {
            const auto& reg_op = std::get<mir::PhysRegOp<X86_64>>(inst.ops[0]);
            uint8_t hw = X86_64::reg_info(reg_op.reg).hw_id;
            if (hw >= 8) rex |= 0x44u;
            emit_opcodes();
            if (auto r = emit_modrm_sib(body, hw & 7u, inst.ops[1], rex, relocs,
                                        static_cast<uint8_t>(matched->imm_bits / 8),
                                        inst.span, diag);
                !r.has_value()) {
                return unexpected(r.error());
            }
            emit_imm(inst.ops[2], matched->imm_bits);
            break;
        }

        case EncKind::I:
            emit_opcodes();
            emit_imm(inst.ops[0], matched->imm_bits);
            break;

        case EncKind::AI:
            emit_opcodes();
            emit_imm(inst.ops[1], matched->imm_bits);
            break;

        case EncKind::D8: {
            emit_opcodes();
            int64_t disp = local_disp.value_or(0);
            if (auto* im = std::get_if<mir::ImmOp>(&inst.ops[0])) disp = im->value;
            body.emit_u8(static_cast<uint8_t>(disp & 0xFF));
            break;
        }

        case EncKind::D32: {
            emit_opcodes();
            uint32_t roff = static_cast<uint32_t>(body.size());
            if (auto* lbl = std::get_if<mir::LabelOp>(&inst.ops[0])) {
                if (local_disp.has_value()) {
                    body.emit_u32_le(static_cast<uint32_t>(*local_disp));
                } else {
                    body.emit_u32_le(0);
                    relocs.push_back(EncodedReloc{roff, RelocKind::PC32, lbl->name, -4});
                }
            } else if (auto* im = std::get_if<mir::ImmOp>(&inst.ops[0])) {
                if (!im->symbol.empty()) {
                    body.emit_u32_le(0);
                    relocs.push_back(EncodedReloc{roff, RelocKind::PC32, im->symbol, im->value - 4});
                } else {
                    body.emit_u32_le(static_cast<uint32_t>(im->value));
                }
            }
            break;
        }
    }

    // Reject x86-64 architectural conflict: high-byte registers (ah/bh/ch/dh) cannot be encoded
    // in any instruction that requires a REX prefix (e.g., alongside sil/dil/r8-r15).
    if (rex != 0) {
        for (const auto& op : inst.ops) {
            if (auto* pr = std::get_if<mir::PhysRegOp<X86_64>>(&op)) {
                if (X86_64::reg_info(pr->reg).bank == RegBank::GprHigh8) {
                    return unexpected(diag.error(
                        gen::diag_id(gen::DiagCode::E0700), inst.span,
                        std::format("cannot encode high-byte register '{}' in instruction '{}' "
                                    "requiring a REX prefix",
                                    X86_64::reg_info(pr->reg).name, inst.mnemonic)));
                }
            }
        }
    }

    // Assemble final prefix + REX + body and adjust relocation offsets
    ByteBuf final_buf;
    if (matched->prefix != 0) final_buf.emit_u8(matched->prefix);
    if (rex != 0) final_buf.emit_u8(rex);
    uint32_t prefix_len = static_cast<uint32_t>(final_buf.size());
    final_buf.emit_bytes(body.bytes());
    for (auto& r : relocs) r.offset += prefix_len;

    return EncodeOutput{std::move(final_buf.vec()), std::move(relocs)};
}

InstEffects compute_effects(const mir::MirInst<X86_64>& inst) {
    InstEffects eff;
    auto cands = X86_64::lookup_mnemonic(inst.mnemonic);
    const InstDesc* desc = nullptr;
    for (const auto& d : cands) {
        if (d.op_count == inst.ops.size()) {
            bool ok = true;
            for (uint8_t i = 0; i < d.op_count; ++i) {
                if (!match_operand(d.ops[i], inst.ops[i], std::nullopt, false)) {
                    ok = false;
                    break;
                }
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
        eff.stack_dynamic = (desc->stack_delta_kind == gen::StackDeltaKind::Dynamic);
        eff.flow = desc->flow;
        eff.mem_order = desc->mem_order;
        eff.lint_partial_reg = desc->lint_partial_reg;

        for (uint8_t i = 0; i < desc->imp_read_count; ++i) {
            eff.reads |= X86_64::reg_unit_mask(static_cast<Reg>(desc->imp_reads[i]));
        }
        for (uint8_t i = 0; i < desc->imp_write_count; ++i) {
            eff.writes |= X86_64::reg_write_mask(static_cast<Reg>(desc->imp_writes[i]));
        }
        for (uint8_t i = 0; i < desc->imp_clobber_count; ++i) {
            eff.clobbers |= X86_64::reg_write_mask(static_cast<Reg>(desc->imp_clobbers[i]));
        }

        // Handle explicit `sub rsp, imm` / `add rsp, imm` stack deltas!
        if ((inst.mnemonic == "sub" || inst.mnemonic == "add") && inst.ops.size() == 2) {
            if (auto* pr = std::get_if<mir::PhysRegOp<X86_64>>(&inst.ops[0]);
                pr && pr->reg == Reg::RSP) {
                if (auto* im = std::get_if<mir::ImmOp>(&inst.ops[1]); im && im->symbol.empty()) {
                    eff.stack_delta = static_cast<int32_t>(
                        inst.mnemonic == "sub" ? -im->value : im->value);
                } else {
                    eff.stack_dynamic = true;
                }
            }
        }

        // Special case: `xor reg, reg` / `sub reg, reg` zeroes without reading old value!
        bool is_zero_idiom = (inst.mnemonic == "xor" || inst.mnemonic == "sub") &&
                             inst.ops.size() == 2 &&
                             std::holds_alternative<mir::PhysRegOp<X86_64>>(inst.ops[0]) &&
                             std::holds_alternative<mir::PhysRegOp<X86_64>>(inst.ops[1]) &&
                             std::get<mir::PhysRegOp<X86_64>>(inst.ops[0]).reg ==
                                 std::get<mir::PhysRegOp<X86_64>>(inst.ops[1]).reg;

        for (std::size_t i = 0; i < inst.ops.size() && i < 4; ++i) {
            auto rw = desc->rw[i];
            match(
                inst.ops[i],
                [&](const mir::PhysRegOp<X86_64>& pr) {
                    if ((rw == gen::OpRW::Read || rw == gen::OpRW::ReadWrite) && !is_zero_idiom) {
                        eff.reads |= X86_64::reg_unit_mask(pr.reg);
                    }
                    if (rw == gen::OpRW::Write || rw == gen::OpRW::ReadWrite) {
                        eff.writes |= X86_64::reg_write_mask(pr.reg);
                    }
                },
                [&](const mir::MemOp<X86_64>& m) {
                    if (m.base.has_value()) eff.reads |= X86_64::reg_unit_mask(*m.base);
                    if (m.index.has_value()) eff.reads |= X86_64::reg_unit_mask(*m.index);
                },
                [](const auto&) {});
        }
    }

    eff.clobbers |= inst.extra_clobbers;
    eff.flags_undef |= inst.extra_flag_clobbers;
    if (inst.call_meta.has_value()) {
        eff.clobbers |= inst.call_meta->clobber_mask;
        eff.flags_undef |= inst.call_meta->clobber_flags;
    }
    return eff;
}

std::string print_inst(const mir::MirInst<X86_64>& inst) {
    std::string out = inst.mnemonic;
    for (std::size_t i = 0; i < inst.ops.size(); ++i) {
        out += (i == 0) ? " " : ", ";
        match(
            inst.ops[i],
            [&](const mir::PhysRegOp<X86_64>& pr) { out += X86_64::reg_info(pr.reg).name; },
            [&](const mir::VRegOp& vr) { out += std::format("v{}", vr.id.raw); },
            [&](const mir::ImmOp& im) {
                if (!im.symbol.empty()) out += im.symbol;
                else out += std::to_string(im.value);
            },
            [&](const mir::MemOp<X86_64>& m) {
                if (m.width_bytes == 1) out += "byte ";
                else if (m.width_bytes == 2) out += "word ";
                else if (m.width_bytes == 4) out += "dword ";
                else if (m.width_bytes == 8) out += "qword ";
                out += "[";
                bool first = true;
                if (m.rip_rel) { out += "rip"; first = false; }
                if (m.base.has_value()) {
                    out += X86_64::reg_info(*m.base).name;
                    first = false;
                }
                if (m.index.has_value()) {
                    if (!first) out += " + ";
                    out += X86_64::reg_info(*m.index).name;
                    if (m.scale > 1) out += std::format("*{}", m.scale);
                    first = false;
                }
                if (!m.symbol.empty()) {
                    if (!first) out += " + ";
                    out += m.symbol;
                    first = false;
                }
                if (m.disp != 0 || first) {
                    if (!first) out += (m.disp > 0 ? " + " : " - ");
                    out += std::to_string(!first && m.disp < 0 ? -m.disp : m.disp);
                }
                out += "]";
            },
            [&](const mir::LabelOp& l) { out += l.name; },
            [](const auto&) {});
    }
    return out;
}

std::string print_module(const mir::MirModule<X86_64>& mod) {
    std::string out = "; asmwise x86-64 listing (Intel syntax)\n";
    for (const auto& fn : mod.functions) {
        if (fn.is_extern) {
            out += std::format("extern {}\n", fn.name);
            continue;
        }
        if (fn.is_pub) out += std::format("global {}\n", fn.name);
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

}  // namespace aw::arch::x86_64
