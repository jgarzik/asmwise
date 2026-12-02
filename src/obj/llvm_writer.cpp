#include "obj/llvm_writer.hpp"

#include "core/bits.hpp"
#include "diag_table.hpp"

#include <llvm/Config/llvm-config.h>
#include <llvm/BinaryFormat/COFF.h>
#include <llvm/BinaryFormat/Dwarf.h>
#include <llvm/BinaryFormat/ELF.h>
#include <llvm/MC/MCAsmBackend.h>
#include <llvm/MC/MCAsmInfo.h>
#include <llvm/MC/MCAssembler.h>
#include <llvm/MC/MCCodeEmitter.h>
#include <llvm/MC/MCContext.h>
#include <llvm/MC/MCExpr.h>
#include <llvm/MC/MCFixup.h>
#if __has_include(<llvm/MC/MCFragment.h>)
#include <llvm/MC/MCFragment.h>
#endif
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
#include <llvm/MC/SectionKind.h>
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
#include <vector>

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

// ---- LLVM 18..23+ MC API compatibility adapters (C++23 requires-expressions) ----

template <typename RegistryT = llvm::TargetRegistry>
const llvm::Target* lookup_llvm_target(const llvm::Triple& triple, const std::string& triple_str,
                                       std::string& err) {
    if constexpr (requires { RegistryT::lookupTarget(triple, err); }) {
        return RegistryT::lookupTarget(triple, err);
    } else {
        return RegistryT::lookupTarget(triple_str, err);
    }
}

template <typename TargetT>
llvm::MCRegisterInfo* create_mc_reg_info(const TargetT* target, const llvm::Triple& triple,
                                         const std::string& triple_str) {
    if constexpr (requires { target->createMCRegInfo(triple); }) {
        return target->createMCRegInfo(triple);
    } else {
        return target->createMCRegInfo(triple_str);
    }
}

template <typename TargetT>
llvm::MCAsmInfo* create_mc_asm_info(const TargetT* target, const llvm::MCRegisterInfo& mri,
                                    const llvm::Triple& triple, const std::string& triple_str,
                                    const llvm::MCTargetOptions& opts) {
    if constexpr (requires { target->createMCAsmInfo(mri, triple, opts); }) {
        return target->createMCAsmInfo(mri, triple, opts);
    } else {
        return target->createMCAsmInfo(mri, triple_str, opts);
    }
}

template <typename TargetT>
llvm::MCSubtargetInfo* create_mc_subtarget_info(const TargetT* target, const llvm::Triple& triple,
                                                const std::string& triple_str) {
    if constexpr (requires { target->createMCSubtargetInfo(triple, "", ""); }) {
        return target->createMCSubtargetInfo(triple, "", "");
    } else {
        return target->createMCSubtargetInfo(triple_str, "", "");
    }
}

template <typename TargetT>
llvm::MCStreamer* create_mc_object_streamer(
    const TargetT* target, const llvm::Triple& triple, llvm::MCContext& ctx,
    std::unique_ptr<llvm::MCAsmBackend> mab, std::unique_ptr<llvm::MCObjectWriter> mow,
    std::unique_ptr<llvm::MCCodeEmitter> mce, const llvm::MCSubtargetInfo& sti) {
    if constexpr (requires {
                      target->createMCObjectStreamer(triple, ctx, std::move(mab), std::move(mow),
                                                     std::move(mce), sti);
                  }) {
        return target->createMCObjectStreamer(triple, ctx, std::move(mab), std::move(mow),
                                              std::move(mce), sti);
    } else {
        return target->createMCObjectStreamer(triple, ctx, std::move(mab), std::move(mow),
                                              std::move(mce), sti,
                                              /*RelaxAll=*/false,
                                              /*IncrementalLinkerCompatible=*/false,
                                              /*DWARFMustBeAtTheEnd=*/false);
    }
}

template <typename StreamerT>
void emit_cfi_sections_compat(StreamerT& streamer, bool eh, bool debug) {
    if constexpr (requires { streamer.emitCFISections(eh, debug, false); }) {
        streamer.emitCFISections(eh, debug, false);
    } else {
        streamer.emitCFISections(eh, debug);
    }
}

template <typename StreamerT>
void init_sections_compat(StreamerT& streamer, const llvm::MCSubtargetInfo& sti) {
    if constexpr (requires { streamer.initSections(sti); }) {
        streamer.initSections(sti);
    } else {
        streamer.initSections(false, sti);
    }
}

template <typename StreamerT>
void emit_code_alignment_compat(StreamerT& streamer, llvm::Align align,
                                const llvm::MCSubtargetInfo& sti) {
    if constexpr (requires { streamer.emitCodeAlignment(align, sti); }) {
        streamer.emitCodeAlignment(align, sti);
    } else {
        streamer.emitCodeAlignment(align, &sti);
    }
}

template <typename FragT>
uint32_t frag_current_size(const FragT* f) {
    if constexpr (requires { f->getFixedSize(); }) {
        return static_cast<uint32_t>(f->getFixedSize());
    } else if constexpr (requires { f->getSize(); }) {
        return static_cast<uint32_t>(f->getSize());
    } else {
        return static_cast<uint32_t>(f->getContents().size());
    }
}

template <typename CtxT = llvm::MCContext>
std::unique_ptr<CtxT> make_mc_context(const llvm::Triple& triple, const llvm::MCAsmInfo* mai,
                                      const llvm::MCRegisterInfo* mri,
                                      const llvm::MCSubtargetInfo* sti) {
    if constexpr (requires { CtxT(triple, *mai, mri, sti); }) {
        return std::make_unique<CtxT>(triple, *mai, mri, sti);
    } else if constexpr (requires { CtxT(triple, *mai, *mri, *sti); }) {
        return std::make_unique<CtxT>(triple, *mai, *mri, *sti);
    } else {
        return std::make_unique<CtxT>(triple, mai, mri, sti);
    }
}

template <typename StreamerT, typename FixupT = llvm::MCFixup>
void emit_patched_insn_bytes(StreamerT& streamer, const uint8_t* insn_bytes, std::size_t len,
                             const llvm::MCExpr* expr, llvm::MCFixupKind fk,
                             bool is_pcrel = false) {
    if constexpr (requires {
                      streamer.ensureHeadroom(len);
                      streamer.getCurrentFragment()->appendFixups(
                          llvm::ArrayRef<FixupT>{});
                      FixupT::create(0u, expr, fk, is_pcrel);
                      streamer.appendContents(llvm::ArrayRef<char>{});
                  }) {
        streamer.ensureHeadroom(len);
        auto* f = streamer.getCurrentFragment();
        uint32_t frag_off = frag_current_size(f);
        streamer.appendContents(
            llvm::ArrayRef<char>(reinterpret_cast<const char*>(insn_bytes), len));
        FixupT fixup = FixupT::create(frag_off, expr, fk, is_pcrel);
        f->appendFixups(llvm::ArrayRef<FixupT>(fixup));
    } else if constexpr (requires {
                             streamer.ensureHeadroom(len);
                             streamer.addFixup(expr, fk, is_pcrel);
                             streamer.appendContents(llvm::ArrayRef<char>{});
                         }) {
        streamer.ensureHeadroom(len);
        streamer.addFixup(expr, fk, is_pcrel);
        streamer.appendContents(
            llvm::ArrayRef<char>(reinterpret_cast<const char*>(insn_bytes), len));
    } else if constexpr (requires {
                             streamer.ensureHeadroom(len);
                             streamer.getCurrentFragment()->addFixup(
                                 FixupT::create(0u, expr, fk, is_pcrel));
                             streamer.appendContents(llvm::ArrayRef<char>{});
                         }) {
        streamer.ensureHeadroom(len);
        auto* f = streamer.getCurrentFragment();
        uint32_t frag_off = frag_current_size(f);
        f->addFixup(FixupT::create(frag_off, expr, fk, is_pcrel));
        streamer.appendContents(
            llvm::ArrayRef<char>(reinterpret_cast<const char*>(insn_bytes), len));
    } else if constexpr (requires {
                             streamer.getOrCreateDataFragment()->appendContents(
                                 llvm::ArrayRef<char>{});
                             streamer.getOrCreateDataFragment()->addFixup(
                                 FixupT::create(0u, expr, fk, is_pcrel));
                         }) {
        auto* df = streamer.getOrCreateDataFragment();
        uint32_t frag_off = static_cast<uint32_t>(df->getContents().size());
        df->appendContents(llvm::ArrayRef<char>(reinterpret_cast<const char*>(insn_bytes), len));
        df->addFixup(FixupT::create(frag_off, expr, fk, is_pcrel));
    } else if constexpr (requires {
                             streamer.getOrCreateDataFragment()->addFixup(
                                 FixupT::create(0u, expr, fk, is_pcrel));
                         }) {
        auto* df = streamer.getOrCreateDataFragment();
        uint32_t frag_off = static_cast<uint32_t>(df->getContents().size());
        streamer.MCObjectStreamer::emitBytes(
            llvm::StringRef(reinterpret_cast<const char*>(insn_bytes), len));
        df->addFixup(FixupT::create(frag_off, expr, fk, is_pcrel));
    } else if constexpr (requires {
                             streamer.getOrCreateDataFragment()->getContents().append(
                                 static_cast<const char*>(nullptr),
                                 static_cast<const char*>(nullptr));
                             streamer.getOrCreateDataFragment()->getFixups().push_back(
                                 FixupT::create(0u, expr, fk));
                         }) {
        (void)is_pcrel;
        auto* df = streamer.getOrCreateDataFragment();
        uint32_t frag_off = static_cast<uint32_t>(df->getContents().size());
        df->getContents().append(reinterpret_cast<const char*>(insn_bytes),
                                 reinterpret_cast<const char*>(insn_bytes + len));
        df->getFixups().push_back(FixupT::create(frag_off, expr, fk));
    } else if constexpr (requires {
                             streamer.ensureHeadroom(len);
                             streamer.addFixup(expr, fk);
                             streamer.appendContents(llvm::ArrayRef<char>{});
                         }) {
        (void)is_pcrel;
        streamer.ensureHeadroom(len);
        streamer.addFixup(expr, fk);
        streamer.appendContents(
            llvm::ArrayRef<char>(reinterpret_cast<const char*>(insn_bytes), len));
    } else {
        (void)expr;
        (void)fk;
        (void)is_pcrel;
        streamer.MCObjectStreamer::emitBytes(
            llvm::StringRef(reinterpret_cast<const char*>(insn_bytes), len));
    }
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

std::optional<llvm::MCFixupKind> map_aarch64_fixup_kind(RelocType rt,
                                                        const llvm::MCAsmBackend& mab) {
    switch (rt) {
        case RelocType::Arm64_Call26:
            if (auto k = mab.getFixupKind("R_AARCH64_CALL26")) return k;
            if (auto k = mab.getFixupKind("ARM64_RELOC_BRANCH26")) return k;
            if (auto k = mab.getFixupKind("IMAGE_REL_ARM64_BRANCH26")) return k;
            return llvm::FK_Data_4;
        case RelocType::Arm64_Jump26:
            if (auto k = mab.getFixupKind("R_AARCH64_JUMP26")) return k;
            if (auto k = mab.getFixupKind("ARM64_RELOC_BRANCH26")) return k;
            if (auto k = mab.getFixupKind("IMAGE_REL_ARM64_BRANCH26")) return k;
            return llvm::FK_Data_4;
        case RelocType::Arm64_CondBr19:
            if (auto k = mab.getFixupKind("R_AARCH64_CONDBR19")) return k;
            return llvm::FK_Data_4;
        case RelocType::Arm64_Adrp21:
            if (auto k = mab.getFixupKind("R_AARCH64_ADR_PREL_PG_HI21")) return k;
            if (auto k = mab.getFixupKind("ARM64_RELOC_PAGE21")) return k;
            if (auto k = mab.getFixupKind("IMAGE_REL_ARM64_PAGEBASE_REL21")) return k;
            return llvm::FK_Data_4;
        case RelocType::Arm64_AddLo12:
            if (auto k = mab.getFixupKind("R_AARCH64_ADD_ABS_LO12_NC")) return k;
            if (auto k = mab.getFixupKind("ARM64_RELOC_PAGEOFF12")) return k;
            if (auto k = mab.getFixupKind("IMAGE_REL_ARM64_PAGEOFFSET_12A")) return k;
            return llvm::FK_Data_4;
        default: return std::nullopt;
    }
}

void emit_raw_bytes(llvm::MCObjectStreamer& streamer, llvm::StringRef data, bool is_code) {
    if (is_code) {
        // Bypass target-specific data mapping hooks (e.g., AArch64ELFStreamer emitting `$d`
        // inside `.text`) because these bytes are pre-encoded machine instructions.
        streamer.MCObjectStreamer::emitBytes(data);
    } else {
        streamer.emitBytes(data);
    }
}

// Emit a byte chunk with relocations portably across LLVM 18..23+.
// Byte-replacing relocations (Abs64, Abs32, X86_PC32) use public MCStreamer::emitValue,
// completely avoiding FK_PCRel_4 (removed in LLVM 21+). In-place AArch64 instruction
// fixups use ensureHeadroom/addFixup/appendContents on LLVM 21+ and MCDataFragment on LLVM 18-20.
void emit_bytes_with_relocs(llvm::MCObjectStreamer& streamer, llvm::MCContext& ctx,
                            const llvm::MCAsmBackend& mab, const ObjectFile& obj,
                            std::span<const uint8_t> bytes,
                            std::span<const Relocation> relocs, uint64_t base_offset,
                            bool is_code = false) {
    if (bytes.empty()) return;

    std::vector<const Relocation*> active;
    for (const auto& r : relocs) {
        if (r.offset >= base_offset && r.offset < base_offset + bytes.size()) {
            active.push_back(&r);
        }
    }
    if (active.empty()) {
        emit_raw_bytes(streamer,
                       llvm::StringRef(reinterpret_cast<const char*>(bytes.data()), bytes.size()),
                       is_code);
        return;
    }

    std::sort(active.begin(), active.end(),
              [](const Relocation* a, const Relocation* b) { return a->offset < b->offset; });

    std::size_t cursor = 0;
    for (const Relocation* rp : active) {
        const Relocation& r = *rp;
        std::size_t local_off = static_cast<std::size_t>(r.offset - base_offset);
        if (local_off < cursor) continue;

        if (local_off > cursor) {
            emit_raw_bytes(streamer,
                           llvm::StringRef(reinterpret_cast<const char*>(bytes.data() + cursor),
                                           local_off - cursor),
                           is_code);
            cursor = local_off;
        }

        llvm::MCSymbol* sym = ctx.getOrCreateSymbol(mangle_symbol(obj, r.symbol));
        streamer.visitUsedSymbol(*sym);
        const llvm::MCExpr* expr = llvm::MCSymbolRefExpr::create(sym, ctx);
        int64_t add = r.addend;

        switch (r.type) {
            case RelocType::Abs64:
                if (local_off + 8 <= bytes.size()) {
                    if (add != 0) {
                        expr = llvm::MCBinaryExpr::createAdd(
                            expr, llvm::MCConstantExpr::create(add, ctx), ctx);
                    }
                    streamer.emitValue(expr, 8);
                    cursor = local_off + 8;
                }
                break;
            case RelocType::Abs32:
                if (local_off + 4 <= bytes.size()) {
                    if (add != 0) {
                        expr = llvm::MCBinaryExpr::createAdd(
                            expr, llvm::MCConstantExpr::create(add, ctx), ctx);
                    }
                    streamer.emitValue(expr, 4);
                    cursor = local_off + 4;
                }
                break;
            case RelocType::X86_PC32:
                if (local_off + 4 <= bytes.size()) {
                    if (obj.format == ObjectFormat::MachO64) {
                        // Mach-O disallows `(undef_sym - here)` subtraction; emit a native
                        // 4-byte PC-relative fixup directly. `r.addend` uses the ELF/COFF
                        // convention (-4 for x86-64 RIP = field + 4). LLVM <21's FK_PCRel_4
                        // Mach-O writer adds +4 internally, whereas LLVM 21+'s FK_Data_4
                        // (PCRel=true) writes the addend verbatim (so Mach-O needs add + 4).
#if LLVM_VERSION_MAJOR < 21
                        int64_t macho_add = add;
#else
                        int64_t macho_add = add + 4;
#endif
                        if (macho_add != 0) {
                            expr = llvm::MCBinaryExpr::createAdd(
                                expr, llvm::MCConstantExpr::create(macho_add, ctx), ctx);
                        }
                        const uint8_t zeros[4] = {0, 0, 0, 0};
#if LLVM_VERSION_MAJOR < 21
                        emit_patched_insn_bytes(streamer, zeros, 4, expr, llvm::FK_PCRel_4, true);
#else
                        emit_patched_insn_bytes(streamer, zeros, 4, expr, llvm::FK_Data_4, true);
#endif
                    } else {
                        // Emit `(sym + add) - here` (4 bytes): `here` is at the start of the
                        // 4-byte displacement field, so with `add = -4` (x86-64 RIP = field + 4)
                        // this produces R_X86_64_PC32 (ELF) / IMAGE_REL_AMD64_REL32 (COFF).
                        llvm::MCSymbol* here = ctx.createTempSymbol("pcrel");
                        streamer.emitLabel(here);
                        if (add != 0) {
                            expr = llvm::MCBinaryExpr::createAdd(
                                expr, llvm::MCConstantExpr::create(add, ctx), ctx);
                        }
                        const llvm::MCExpr* diff = llvm::MCBinaryExpr::createSub(
                            expr, llvm::MCSymbolRefExpr::create(here, ctx), ctx);
                        streamer.emitValue(diff, 4);
                    }
                    cursor = local_off + 4;
                }
                break;
            case RelocType::Arm64_Call26:
            case RelocType::Arm64_Jump26:
            case RelocType::Arm64_CondBr19:
            case RelocType::Arm64_Adrp21:
            case RelocType::Arm64_AddLo12:
                if (local_off + 4 <= bytes.size()) {
                    if (add != 0) {
                        expr = llvm::MCBinaryExpr::createAdd(
                            expr, llvm::MCConstantExpr::create(add, ctx), ctx);
                    }
                    auto fk = map_aarch64_fixup_kind(r.type, mab);
                    if (fk.has_value()) {
                        emit_patched_insn_bytes(streamer, bytes.data() + local_off, 4, expr, *fk);
                    } else {
                        emit_raw_bytes(
                            streamer,
                            llvm::StringRef(
                                reinterpret_cast<const char*>(bytes.data() + local_off), 4),
                            is_code);
                    }
                    cursor = local_off + 4;
                }
                break;
        }
    }

    if (cursor < bytes.size()) {
        emit_raw_bytes(streamer,
                       llvm::StringRef(reinterpret_cast<const char*>(bytes.data() + cursor),
                                       bytes.size() - cursor),
                       is_code);
    }
}

// Emit a 4-byte DWARF section-relative offset (relocated on ELF/COFF, section-offset on Mach-O).
void emit_dwarf_sec_offset(llvm::MCObjectStreamer& streamer, llvm::MCContext& ctx,
                           const ObjectFile& obj, llvm::MCSymbol* sym, int32_t macho_offset) {
    switch (obj.format) {
        case ObjectFormat::ELF64:
            streamer.emitValue(llvm::MCSymbolRefExpr::create(sym, ctx), 4);
            break;
        case ObjectFormat::COFF64:
            streamer.emitCOFFSecRel32(sym, 0);
            break;
        case ObjectFormat::MachO64:
            streamer.emitInt32(macho_offset);
            break;
    }
}

// Resolve an MC section for a static data symbol (supports .rodata, .data, .bss, and custom).
template <typename CtxT>
llvm::MCSection* resolve_data_section(CtxT& ctx, const llvm::MCObjectFileInfo& mofi,
                                      const ObjectFile& obj, const std::string& name) {
    if (name == ".data") return mofi.getDataSection();
    if (name == ".rodata") return mofi.getReadOnlySection();
    if (name == ".bss") return mofi.getBSSSection();

    switch (obj.format) {
        case ObjectFormat::ELF64:
            return ctx.getELFSection(name, llvm::ELF::SHT_PROGBITS,
                                     llvm::ELF::SHF_ALLOC | llvm::ELF::SHF_WRITE);
        case ObjectFormat::COFF64: {
            unsigned chars = llvm::COFF::IMAGE_SCN_CNT_INITIALIZED_DATA |
                             llvm::COFF::IMAGE_SCN_MEM_READ | llvm::COFF::IMAGE_SCN_MEM_WRITE;
            if constexpr (requires { ctx.getCOFFSection(name, chars); }) {
                return ctx.getCOFFSection(name, chars);
            } else {
                return ctx.getCOFFSection(name, chars, llvm::SectionKind::getData());
            }
        }
        case ObjectFormat::MachO64: {
            // Mach-O section names are limited to 16 chars and usually use `__name`
            std::string sec_name = name;
            if (!sec_name.empty() && sec_name[0] == '.') {
                sec_name = "__" + sec_name.substr(1);
            }
            if (sec_name.size() > 16) sec_name.resize(16);
            return ctx.getMachOSection("__DATA", sec_name, 0, llvm::SectionKind::getData());
        }
    }
    return mofi.getReadOnlySection();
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
    constexpr char kProducer[] = "asmwise 1.0.0";
    constexpr int32_t kProducerLen = static_cast<int32_t>(sizeof(kProducer));  // includes NUL (14)
    streamer.switchSection(str_sec);
    llvm::MCSymbol* prod_sym = ctx.createTempSymbol("dstr_prod");
    streamer.emitLabel(prod_sym);
    streamer.emitBytes(llvm::StringRef(kProducer, sizeof(kProducer)));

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
    emit_dwarf_sec_offset(streamer, ctx, obj, abbrev_start, 0);

    // DIE 1: compile_unit
    streamer.emitULEB128IntValue(1);
    emit_dwarf_sec_offset(streamer, ctx, obj, prod_sym, 0);
    streamer.emitInt16(llvm::dwarf::DW_LANG_Mips_Assembler);
    emit_dwarf_sec_offset(streamer, ctx, obj, file_sym, kProducerLen);
    streamer.emitSymbolValue(text_start, 8);
    const llvm::MCExpr* text_size = llvm::MCBinaryExpr::createSub(
        llvm::MCSymbolRefExpr::create(text_end, ctx),
        llvm::MCSymbolRefExpr::create(text_start, ctx), ctx);
    streamer.emitValue(text_size, 8);
    if (line_sec) {
        if (llvm::MCSymbol* line_sym = streamer.getDwarfLineTableSymbol(0)) {
            emit_dwarf_sec_offset(streamer, ctx, obj, line_sym, 0);
        } else {
            streamer.emitInt32(0);
        }
    }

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
    const llvm::Target* target = lookup_llvm_target(triple, triple_str, err);
    if (!target) {
        return unexpected(diag.error(
            gen::diag_id(gen::DiagCode::E0703), SourceSpan{},
            std::format("LLVM target lookup failed for '{}': {}", triple_str, err)));
    }

    llvm::MCTargetOptions mc_opts;
    mc_opts.Dwarf64 = false;

    std::unique_ptr<llvm::MCRegisterInfo> mri(create_mc_reg_info(target, triple, triple_str));
    std::unique_ptr<llvm::MCAsmInfo> mai(
        create_mc_asm_info(target, *mri, triple, triple_str, mc_opts));
    std::unique_ptr<llvm::MCInstrInfo> mii(target->createMCInstrInfo());
    std::unique_ptr<llvm::MCSubtargetInfo> sti(create_mc_subtarget_info(target, triple, triple_str));

    auto ctx_ptr = make_mc_context(triple, mai.get(), mri.get(), sti.get());
    llvm::MCContext& ctx = *ctx_ptr;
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

    std::unique_ptr<llvm::MCStreamer> streamer_base(create_mc_object_streamer(
        target, triple, ctx, std::move(mab), std::move(mow), std::move(mce), *sti));
    auto* streamer = static_cast<llvm::MCObjectStreamer*>(streamer_base.get());

    init_sections_compat(*streamer, *sti);

    // Register DWARF v5 source files for .debug_line
    if (obj.emit_debug_unwind) {
        if (obj.format != ObjectFormat::COFF64) {
            emit_cfi_sections_compat(*streamer, true, false);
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
    if (!obj.functions.empty() && obj.arch == gen::ArchKind::AArch64 &&
        obj.format == ObjectFormat::ELF64) {
        // ELF for ARM64 requires a `$x` mapping symbol so disassemblers decode `.text` as A64.
        llvm::MCSymbol* map_x = ctx.getOrCreateSymbol("$x");
        streamer->emitLabel(map_x);
    }

    for (const auto& fn : obj.functions) {
        emit_code_alignment_compat(*streamer, llvm::Align(16), *sti);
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

        auto emit_win_push_reg = [&](uint16_t dwarf_reg) {
            if (obj.arch != gen::ArchKind::X86_64) return;
            if (auto llvm_reg = mri->getLLVMRegNum(dwarf_reg, /*isEH=*/false); llvm_reg.has_value()) {
                streamer->emitWinCFIPushReg(llvm::MCRegister(*llvm_reg));
            }
        };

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
                            emit_win_push_reg(c.dwarf_reg);
                            break;
                        case mir::CfiKind::DefCfaOffset:
                            if (c.dwarf_reg != 0) emit_win_push_reg(c.dwarf_reg);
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
                                       obj.text_relocs, fn.start_offset + a, /*is_code=*/true);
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

    // ---- 2. Emit static data symbols (.rodata / .data / .bss / custom) ----
    for (const auto& ds : obj.data_symbols) {
        llvm::MCSection* sec = resolve_data_section(ctx, *mofi, obj, ds.section);
        streamer->switchSection(sec);
        streamer->emitValueToAlignment(llvm::Align(std::max<uint32_t>(1, ds.align)));
        llvm::MCSymbol* sym = ctx.getOrCreateSymbol(mangle_symbol(obj, ds.name));
        if (ds.is_global) streamer->emitSymbolAttribute(sym, llvm::MCSA_Global);
        if (obj.format == ObjectFormat::ELF64) {
            streamer->emitSymbolAttribute(sym, llvm::MCSA_ELF_TypeObject);
        }
        streamer->emitLabel(sym);
        if (ds.section == ".bss" && ds.relocs.empty()) {
            streamer->emitZeros(ds.bytes.size());
        } else {
            emit_bytes_with_relocs(*streamer, ctx, *mab_ptr, obj, ds.bytes, ds.relocs, 0);
        }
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
