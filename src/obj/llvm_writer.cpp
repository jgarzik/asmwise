#include "obj/llvm_writer.hpp"

#include "core/bits.hpp"
#include "diag_table.hpp"

#include <llvm/BinaryFormat/Dwarf.h>
#include <llvm/MC/MCAsmBackend.h>
#include <llvm/MC/MCAsmInfo.h>
#include <llvm/MC/MCAssembler.h>
#include <llvm/MC/MCCodeEmitter.h>
#include <llvm/MC/MCContext.h>
#include <llvm/MC/MCExpr.h>
#include <llvm/MC/MCFixup.h>
#include <llvm/MC/MCFragment.h>
#include <llvm/MC/MCInstrInfo.h>
#include <llvm/MC/MCObjectFileInfo.h>
#include <llvm/MC/MCObjectStreamer.h>
#include <llvm/MC/MCObjectWriter.h>
#include <llvm/MC/MCRegisterInfo.h>
#include <llvm/MC/MCSection.h>
#include <llvm/MC/MCSectionCOFF.h>
#include <llvm/MC/MCSectionELF.h>
#include <llvm/MC/MCSectionMachO.h>
#include <llvm/MC/MCStreamer.h>
#include <llvm/MC/MCSubtargetInfo.h>
#include <llvm/MC/MCSymbol.h>
#include <llvm/MC/MCTargetOptions.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Support/SmallVectorMemoryBuffer.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/TargetParser/Triple.h>

#include <algorithm>
#include <format>
#include <fstream>
#include <memory>
#include <mutex>

namespace aw::obj {

namespace {

void ensure_llvm_targets_initialized() {
    static std::once_flag once;
    std::call_once(once, []() {
        LLVMInitializeX86TargetInfo();
        LLVMInitializeX86TargetMC();
        LLVMInitializeAArch64TargetInfo();
        LLVMInitializeAArch64TargetMC();
    });
}

std::string build_llvm_triple(const ObjectFile& obj) {
    std::string arch = (obj.arch == gen::ArchKind::X86_64) ? "x86_64" : "aarch64";
    switch (obj.format) {
        case ObjectFormat::ELF64: return arch + "-unknown-linux-gnu";
        case ObjectFormat::MachO64: return arch + "-apple-macosx14.0";
        case ObjectFormat::COFF64: return arch + "-pc-windows-msvc";
    }
    return arch + "-unknown-linux-gnu";
}

// On Mach-O, C/linker-visible symbols are prefixed with `_`.
std::string mangle_symbol(const ObjectFile& obj, const std::string& name) {
    if (obj.format == ObjectFormat::MachO64 && !name.empty() && name[0] != '_' && name[0] != '.') {
        return "_" + name;
    }
    return name;
}

std::optional<llvm::MCFixupKind> map_fixup_kind(const ObjectFile& obj, RelocType rt,
                                                const llvm::MCAsmBackend& mab) {
    switch (rt) {
        case RelocType::Abs64: return llvm::FK_Data_8;
        case RelocType::Abs32: return llvm::FK_Data_4;
        case RelocType::X86_PC32: return llvm::FK_PCRel_4;
        case RelocType::Arm64_Call26:
            if (auto k = mab.getFixupKind("R_AARCH64_CALL26")) return k;
            if (auto k = mab.getFixupKind("ARM64_RELOC_BRANCH26")) return k;
            if (auto k = mab.getFixupKind("IMAGE_REL_ARM64_BRANCH26")) return k;
            return llvm::FK_PCRel_4;
        case RelocType::Arm64_Jump26:
            if (auto k = mab.getFixupKind("R_AARCH64_JUMP26")) return k;
            if (auto k = mab.getFixupKind("ARM64_RELOC_BRANCH26")) return k;
            if (auto k = mab.getFixupKind("IMAGE_REL_ARM64_BRANCH26")) return k;
            return llvm::FK_PCRel_4;
        case RelocType::Arm64_CondBr19:
            if (auto k = mab.getFixupKind("R_AARCH64_CONDBR19")) return k;
            return llvm::FK_PCRel_4;
        case RelocType::Arm64_Adrp21:
            if (auto k = mab.getFixupKind("R_AARCH64_ADR_PREL_PG_HI21")) return k;
            if (auto k = mab.getFixupKind("ARM64_RELOC_PAGE21")) return k;
            if (auto k = mab.getFixupKind("IMAGE_REL_ARM64_PAGEBASE_REL21")) return k;
            return llvm::FK_PCRel_4;
        case RelocType::Arm64_AddLo12:
            if (auto k = mab.getFixupKind("R_AARCH64_ADD_ABS_LO12_NC")) return k;
            if (auto k = mab.getFixupKind("ARM64_RELOC_PAGEOFF12")) return k;
            if (auto k = mab.getFixupKind("IMAGE_REL_ARM64_PAGEOFFSET_12A")) return k;
            return llvm::FK_Data_4;
    }
    (void)obj;
    return std::nullopt;
}

// Emit a byte chunk with fixups directly into LLVM MC's current MCDataFragment.
void emit_bytes_with_relocs(llvm::MCObjectStreamer& streamer, llvm::MCContext& ctx,
                            const llvm::MCAsmBackend& mab, const ObjectFile& obj,
                            std::span<const uint8_t> bytes,
                            std::span<const Relocation> relocs, uint64_t base_offset) {
    if (bytes.empty()) return;
    llvm::MCDataFragment* df = streamer.getOrCreateDataFragment();
    uint32_t frag_base = static_cast<uint32_t>(df->getContents().size());
    df->getContents().append(reinterpret_cast<const char*>(bytes.data()),
                             reinterpret_cast<const char*>(bytes.data() + bytes.size()));

    for (const auto& r : relocs) {
        if (r.offset < base_offset || r.offset >= base_offset + bytes.size()) continue;
        uint32_t local_off = static_cast<uint32_t>(r.offset - base_offset);
        llvm::MCSymbol* sym = ctx.getOrCreateSymbol(mangle_symbol(obj, r.symbol));
        streamer.getAssembler().registerSymbol(*sym);
        const llvm::MCExpr* expr = llvm::MCSymbolRefExpr::create(sym, ctx);
        int64_t add = r.addend;
        // LLVM's FK_PCRel_4 on ELF/Mach-O/COFF already adds PC-relative offset from fixup start
        // on COFF/Mach-O, whereas ELF R_X86_64_PC32 expects addend = -4 (already encoded in r.addend).
        if (r.type == RelocType::X86_PC32 && obj.format != ObjectFormat::ELF64) {
            add += 4;
        }
        if (add != 0) {
            expr = llvm::MCBinaryExpr::createAdd(expr, llvm::MCConstantExpr::create(add, ctx), ctx);
        }
        auto fk = map_fixup_kind(obj, r.type, mab);
        if (fk.has_value()) {
            df->getFixups().push_back(llvm::MCFixup::create(frag_base + local_off, expr, *fk));
        }
    }
}

// Emit minimal DWARF v5 .debug_abbrev + .debug_info + .debug_str compilation unit + subprograms.
void emit_dwarf5_info(llvm::MCObjectStreamer& streamer, llvm::MCContext& ctx,
                      const llvm::MCObjectFileInfo& mofi, const ObjectFile& obj,
                      llvm::MCSymbol* text_start, llvm::MCSymbol* text_end) {
    llvm::MCSection* abbrev_sec = mofi.getDwarfAbbrevSection();
    llvm::MCSection* info_sec = mofi.getDwarfInfoSection();
    llvm::MCSection* str_sec = mofi.getDwarfStrSection();
    llvm::MCSection* line_sec = mofi.getDwarfLineSection();
    if (!abbrev_sec || !info_sec || !str_sec) return;

    // 1. .debug_str: producer + main source filename
    streamer.switchSection(str_sec);
    llvm::MCSymbol* prod_sym = ctx.createTempSymbol("dstr_prod");
    streamer.emitLabel(prod_sym);
    streamer.emitBytes(llvm::StringRef("asmwise 0.1.0\0", 14));

    llvm::MCSymbol* file_sym = ctx.createTempSymbol("dstr_file");
    streamer.emitLabel(file_sym);
    std::string main_file = obj.source_files.empty() ? "module.aw" : obj.source_files[0].path;
    streamer.emitBytes(llvm::StringRef(main_file.c_str(), main_file.size() + 1));

    // 2. .debug_abbrev:
    //   Abbrev 1: DW_TAG_compile_unit (has_children)
    //     DW_AT_producer (DW_FORM_strp)
    //     DW_AT_language (DW_FORM_data2)
    //     DW_AT_name     (DW_FORM_strp)
    //     DW_AT_low_pc   (DW_FORM_addr)
    //     DW_AT_high_pc  (DW_FORM_data8)
    //     DW_AT_stmt_list (DW_FORM_sec_offset)
    //   Abbrev 2: DW_TAG_subprogram (no_children)
    //     DW_AT_name     (DW_FORM_string)
    //     DW_AT_low_pc   (DW_FORM_addr)
    //     DW_AT_high_pc  (DW_FORM_data8)
    streamer.switchSection(abbrev_sec);
    llvm::MCSymbol* abbrev_start = ctx.createTempSymbol("dabbrev_start");
    streamer.emitLabel(abbrev_start);
    ByteBuf ab;
    // Abbrev 1: compile_unit
    ab.emit_uleb128(1);
    ab.emit_uleb128(llvm::dwarf::DW_TAG_compile_unit);
    ab.emit_u8(llvm::dwarf::DW_CHILDREN_yes);
    ab.emit_uleb128(llvm::dwarf::DW_AT_producer);  ab.emit_uleb128(llvm::dwarf::DW_FORM_strp);
    ab.emit_uleb128(llvm::dwarf::DW_AT_language);  ab.emit_uleb128(llvm::dwarf::DW_FORM_data2);
    ab.emit_uleb128(llvm::dwarf::DW_AT_name);      ab.emit_uleb128(llvm::dwarf::DW_FORM_strp);
    ab.emit_uleb128(llvm::dwarf::DW_AT_low_pc);    ab.emit_uleb128(llvm::dwarf::DW_FORM_addr);
    ab.emit_uleb128(llvm::dwarf::DW_AT_high_pc);   ab.emit_uleb128(llvm::dwarf::DW_FORM_data8);
    if (line_sec) {
        ab.emit_uleb128(llvm::dwarf::DW_AT_stmt_list);
        ab.emit_uleb128(llvm::dwarf::DW_FORM_sec_offset);
    }
    ab.emit_uleb128(0); ab.emit_uleb128(0);
    // Abbrev 2: subprogram
    ab.emit_uleb128(2);
    ab.emit_uleb128(llvm::dwarf::DW_TAG_subprogram);
    ab.emit_u8(llvm::dwarf::DW_CHILDREN_no);
    ab.emit_uleb128(llvm::dwarf::DW_AT_name);      ab.emit_uleb128(llvm::dwarf::DW_FORM_string);
    ab.emit_uleb128(llvm::dwarf::DW_AT_low_pc);    ab.emit_uleb128(llvm::dwarf::DW_FORM_addr);
    ab.emit_uleb128(llvm::dwarf::DW_AT_high_pc);   ab.emit_uleb128(llvm::dwarf::DW_FORM_data8);
    ab.emit_uleb128(0); ab.emit_uleb128(0);
    // End of abbrev table
    ab.emit_uleb128(0);
    streamer.emitBytes(llvm::StringRef(reinterpret_cast<const char*>(ab.bytes().data()), ab.size()));

    // 3. .debug_info (DWARF v5 CU header: unit_length[4], version=5[2], unit_type=DW_UT_compile[1],
    //    addr_size=8[1], abbrev_offset[4])
    streamer.switchSection(info_sec);
    llvm::MCSymbol* cu_start = ctx.createTempSymbol("dcu_start");
    llvm::MCSymbol* cu_end = ctx.createTempSymbol("dcu_end");
    const llvm::MCExpr* cu_len = llvm::MCBinaryExpr::createSub(
        llvm::MCSymbolRefExpr::create(cu_end, ctx),
        llvm::MCSymbolRefExpr::create(cu_start, ctx), ctx);
    streamer.emitValue(cu_len, 4);
    streamer.emitLabel(cu_start);
    streamer.emitInt16(5);                                  // DWARF version 5
    streamer.emitInt8(llvm::dwarf::DW_UT_compile);          // DW_UT_compile
    streamer.emitInt8(8);                                   // 64-bit address size
    streamer.emitInt32(0);                                  // abbrev offset = 0

    // DIE 1: compile_unit
    streamer.emitULEB128IntValue(1);
    streamer.emitInt32(0);                                  // producer at .debug_str+0
    streamer.emitInt16(llvm::dwarf::DW_LANG_Mips_Assembler);
    streamer.emitInt32(14);                                 // file at .debug_str+14
    streamer.emitSymbolValue(text_start, 8);
    const llvm::MCExpr* text_size = llvm::MCBinaryExpr::createSub(
        llvm::MCSymbolRefExpr::create(text_end, ctx),
        llvm::MCSymbolRefExpr::create(text_start, ctx), ctx);
    streamer.emitValue(text_size, 8);
    if (line_sec) streamer.emitInt32(0);                    // stmt_list = .debug_line+0

    // Children: DW_TAG_subprogram for each function
    for (const auto& fn : obj.functions) {
        streamer.emitULEB128IntValue(2);
        streamer.emitBytes(llvm::StringRef(fn.name.c_str(), fn.name.size() + 1));
        llvm::MCSymbol* fsym = ctx.getOrCreateSymbol(mangle_symbol(obj, fn.name));
        streamer.emitSymbolValue(fsym, 8);
        streamer.emitInt64(fn.size);
    }
    streamer.emitInt8(0);  // end children
    streamer.emitLabel(cu_end);
}

}  // namespace

Result<std::vector<uint8_t>> emit_object_bytes(const ObjectFile& obj, DiagEngine& diag) {
    ensure_llvm_targets_initialized();

    std::string triple_str = build_llvm_triple(obj);
    llvm::Triple triple(triple_str);
    std::string err;
    const llvm::Target* target = llvm::TargetRegistry::lookupTarget(triple_str, err);
    if (!target) {
        return unexpected(diag.error(
            gen::diag_id(gen::DiagCode::E0703), SourceSpan{},
            std::format("LLVM target lookup failed for '{}': {}", triple_str, err)));
    }

    llvm::MCTargetOptions mc_opts;
    mc_opts.Dwarf64 = false;

    std::unique_ptr<llvm::MCRegisterInfo> mri(target->createMCRegInfo(triple_str));
    std::unique_ptr<llvm::MCAsmInfo> mai(target->createMCAsmInfo(*mri, triple_str, mc_opts));
    std::unique_ptr<llvm::MCInstrInfo> mii(target->createMCInstrInfo());
    std::unique_ptr<llvm::MCSubtargetInfo> sti(target->createMCSubtargetInfo(triple_str, "", ""));

    llvm::MCContext ctx(triple, mai.get(), mri.get(), sti.get());
    std::unique_ptr<llvm::MCObjectFileInfo> mofi(
        target->createMCObjectFileInfo(ctx, /*PIC=*/true));
    ctx.setObjectFileInfo(mofi.get());
    ctx.setDwarfVersion(5);

    llvm::SmallVector<char, 0> out_buf;
    llvm::raw_svector_ostream os(out_buf);

    std::unique_ptr<llvm::MCCodeEmitter> mce(target->createMCCodeEmitter(*mii, ctx));
    std::unique_ptr<llvm::MCAsmBackend> mab(target->createMCAsmBackend(*sti, *mri, mc_opts));
    const llvm::MCAsmBackend* mab_ptr = mab.get();
    std::unique_ptr<llvm::MCObjectWriter> mow(mab->createObjectWriter(os));

    std::unique_ptr<llvm::MCStreamer> streamer_base(target->createMCObjectStreamer(
        triple, ctx, std::move(mab), std::move(mow), std::move(mce), *sti,
        /*RelaxAll=*/false, /*IncrementalLinkerCompatible=*/false,
        /*DWARFMustBeAtTheEnd=*/false));
    auto* streamer = static_cast<llvm::MCObjectStreamer*>(streamer_base.get());

    streamer->initSections(false, *sti);

    // Register DWARF v5 source files for .debug_line
    if (obj.emit_debug_unwind) {
        if (obj.format != ObjectFormat::COFF64) {
            streamer->emitCFISections(true, false);
        }
        if (obj.source_files.empty()) {
            ctx.setMCLineTableRootFile(0, ".", "module.aw", std::nullopt, std::nullopt);
            (void)streamer->emitDwarfFileDirective(1, ".", "module.aw");
        } else {
            ctx.setMCLineTableRootFile(0, ".", obj.source_files[0].path, std::nullopt, std::nullopt);
            for (const auto& sf : obj.source_files) {
                (void)streamer->emitDwarfFileDirective(sf.id, ".", sf.path);
            }
        }
    }

    // ---- 1. Emit .text functions + CFI / Win64 SEH + DWARF v5 line directives ----
    streamer->switchSection(mofi->getTextSection());
    llvm::MCSymbol* text_start = ctx.createTempSymbol("text_start");
    streamer->emitLabel(text_start);

    for (const auto& fn : obj.functions) {
        streamer->emitValueToAlignment(llvm::Align(16));
        llvm::MCSymbol* fsym = ctx.getOrCreateSymbol(mangle_symbol(obj, fn.name));
        if (fn.is_global) {
            streamer->emitSymbolAttribute(fsym, llvm::MCSA_Global);
        }
        if (obj.format == ObjectFormat::ELF64) {
            streamer->emitSymbolAttribute(fsym, llvm::MCSA_ELF_TypeFunction);
        }
        streamer->emitLabel(fsym);

        bool use_win_seh = obj.emit_debug_unwind && obj.format == ObjectFormat::COFF64;
        bool use_cfi = obj.emit_debug_unwind && obj.format != ObjectFormat::COFF64;

        if (use_cfi) {
            streamer->emitCFIStartProc(false);
        } else if (use_win_seh) {
            streamer->emitWinCFIStartProc(fsym);
            if (obj.arch == gen::ArchKind::AArch64) {
                // Emit valid ARM64 SEH .pdata/.xdata entry via end-of-prologue marker
                streamer->emitWinCFIEndProlog();
            }
        }

        // Partition function bytes at line & CFI checkpoints so line/unwind offsets stay exact!
        std::vector<uint64_t> splits;
        splits.push_back(0);
        splits.push_back(fn.size);
        for (const auto& lr : fn.lines) {
            if (lr.offset >= fn.start_offset && lr.offset <= fn.start_offset + fn.size) {
                splits.push_back(lr.offset - fn.start_offset);
            }
        }
        for (const auto& cf : fn.cfi_ops) {
            if (cf.offset <= fn.size) splits.push_back(cf.offset);
        }
        std::sort(splits.begin(), splits.end());
        splits.erase(std::unique(splits.begin(), splits.end()), splits.end());

        std::size_t line_idx = 0;
        std::size_t cfi_idx = 0;
        bool win_prolog_ended = (use_win_seh && obj.arch == gen::ArchKind::AArch64);

        auto emit_cfi_at = [&](uint64_t rel_off) {
            while (cfi_idx < fn.cfi_ops.size() && fn.cfi_ops[cfi_idx].offset == rel_off) {
                const auto& c = fn.cfi_ops[cfi_idx].op;
                if (use_cfi) {
                    switch (c.kind) {
                        case mir::CfiKind::DefCfaOffset:
                            streamer->emitCFIDefCfaOffset(c.offset);
                            break;
                        case mir::CfiKind::DefCfaRegister:
                            streamer->emitCFIDefCfaRegister(c.dwarf_reg);
                            break;
                        case mir::CfiKind::OffsetReg:
                            streamer->emitCFIOffset(c.dwarf_reg, c.offset);
                            break;
                        case mir::CfiKind::RestoreReg:
                            streamer->emitCFIRestore(c.dwarf_reg);
                            break;
                        default: break;
                    }
                } else if (use_win_seh) {
                    switch (c.kind) {
                        case mir::CfiKind::PushReg:
                            if (obj.arch == gen::ArchKind::X86_64) {
                                streamer->emitWinCFIPushReg(llvm::MCRegister(c.seh_reg));
                            }
                            break;
                        case mir::CfiKind::AllocStack:
                            if (c.offset > 0) {
                                streamer->emitWinCFIAllocStack(static_cast<unsigned>(c.offset));
                            }
                            break;
                        case mir::CfiKind::EndProlog:
                            streamer->emitWinCFIEndProlog();
                            win_prolog_ended = true;
                            break;
                        default: break;
                    }
                    if (c.end_prolog && !win_prolog_ended) {
                        streamer->emitWinCFIEndProlog();
                        win_prolog_ended = true;
                    }
                }
                ++cfi_idx;
            }
        };

        for (std::size_t s = 0; s + 1 < splits.size(); ++s) {
            uint64_t a = splits[s];
            uint64_t b = splits[s + 1];
            if (obj.emit_debug_unwind) {
                while (line_idx < fn.lines.size() &&
                       fn.lines[line_idx].offset == fn.start_offset + a) {
                    const auto& lr = fn.lines[line_idx];
                    streamer->emitDwarfLocDirective(lr.file_id, lr.line, lr.col, 0, 0, 0, "");
                    ++line_idx;
                }
            }
            emit_cfi_at(a);
            if (b > a) {
                std::span<const uint8_t> slice{
                    obj.text_bytes.data() + fn.start_offset + a, static_cast<std::size_t>(b - a)};
                emit_bytes_with_relocs(*streamer, ctx, *mab_ptr, obj, slice,
                                       obj.text_relocs, fn.start_offset + a);
            }
        }
        emit_cfi_at(fn.size);

        if (use_cfi) {
            streamer->emitCFIEndProc();
        } else if (use_win_seh) {
            if (!win_prolog_ended) streamer->emitWinCFIEndProlog();
            if (obj.arch == gen::ArchKind::AArch64) {
                streamer->emitWinCFIFuncletOrFuncEnd();
            }
            streamer->emitWinCFIEndProc();
        }
        if (obj.format == ObjectFormat::ELF64) {
            llvm::MCSymbol* fend = ctx.createTempSymbol("func_end");
            streamer->emitLabel(fend);
            const llvm::MCExpr* sz = llvm::MCBinaryExpr::createSub(
                llvm::MCSymbolRefExpr::create(fend, ctx),
                llvm::MCSymbolRefExpr::create(fsym, ctx), ctx);
            streamer->emitELFSize(fsym, sz);
        }
    }

    llvm::MCSymbol* text_end = ctx.createTempSymbol("text_end");
    streamer->emitLabel(text_end);

    // ---- 2. Emit static data symbols (.rodata / .data) ----
    for (const auto& ds : obj.data_symbols) {
        llvm::MCSection* sec = (ds.section == ".data") ? mofi->getDataSection()
                                                       : mofi->getReadOnlySection();
        streamer->switchSection(sec);
        streamer->emitValueToAlignment(llvm::Align(std::max<uint32_t>(1, ds.align)));
        llvm::MCSymbol* sym = ctx.getOrCreateSymbol(mangle_symbol(obj, ds.name));
        if (ds.is_global) streamer->emitSymbolAttribute(sym, llvm::MCSA_Global);
        if (obj.format == ObjectFormat::ELF64) {
            streamer->emitSymbolAttribute(sym, llvm::MCSA_ELF_TypeObject);
        }
        streamer->emitLabel(sym);
        emit_bytes_with_relocs(*streamer, ctx, *mab_ptr, obj, ds.bytes, ds.relocs, 0);
        if (obj.format == ObjectFormat::ELF64) {
            streamer->emitELFSize(sym, llvm::MCConstantExpr::create(
                                           static_cast<int64_t>(ds.bytes.size()), ctx));
        }
    }

    // ---- 3. Emit DWARF v5 .debug_info / .debug_abbrev / .debug_str ----
    if (obj.emit_debug_unwind) {
        emit_dwarf5_info(*streamer, ctx, *mofi, obj, text_start, text_end);
    }

    streamer->finish();

    std::vector<uint8_t> result(out_buf.size());
    std::copy(out_buf.begin(), out_buf.end(), reinterpret_cast<char*>(result.data()));
    return result;
}

Result<void> write_object_file(const ObjectFile& obj, const std::string& path, DiagEngine& diag) {
    auto bytes = emit_object_bytes(obj, diag);
    if (!bytes.has_value()) return unexpected(bytes.error());

    std::ofstream ofs(path, std::ios::binary);
    if (!ofs) {
        return unexpected(diag.error(
            gen::diag_id(gen::DiagCode::E0703), SourceSpan{},
            std::format("cannot open output object file '{}' for writing", path)));
    }
    ofs.write(reinterpret_cast<const char*>(bytes->data()),
              static_cast<std::streamsize>(bytes->size()));
    if (!ofs) {
        return unexpected(diag.error(
            gen::diag_id(gen::DiagCode::E0703), SourceSpan{},
            std::format("I/O error writing output object file '{}'", path)));
    }
    return {};
}

}  // namespace aw::obj
