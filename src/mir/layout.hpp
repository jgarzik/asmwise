#pragma once

#include "arch/aarch64/encode.hpp"
#include "arch/x86_64/encode.hpp"
#include "core/diag.hpp"
#include "core/source.hpp"
#include "diag_table.hpp"
#include "mir/mir.hpp"
#include "obj/object.hpp"

#include <cstdint>
#include <format>
#include <unordered_map>
#include <vector>

namespace aw::mir {

// Fixpoint section/block layout, branch relaxation, and encoding: MirModule<Arch> -> obj::ObjectFile
template <arch::TargetArch Arch>
[[nodiscard]] Result<obj::ObjectFile> layout_and_encode(
    const MirModule<Arch>& mod,
    const SourceManager& sm,
    obj::ObjectFormat fmt,
    bool emit_debug_unwind,
    DiagEngine& diag) {
    obj::ObjectFile out;
    out.arch = Arch::kKind;
    out.format = fmt;
    out.os = mod.target.os;
    out.emit_debug_unwind = emit_debug_unwind;

    for (uint32_t i = 0; i < sm.file_count(); ++i) {
        out.source_files.push_back(obj::SourceFileEntry{
            i + 1, std::string(sm.file(FileId{i}).path()),
        });
    }

    // Collect data symbols
    for (const auto& d : mod.data_items) {
        obj::DataSymbol ds;
        ds.name = d.name;
        ds.section = d.section;
        ds.is_global = d.is_pub;
        ds.align = d.align;
        ds.bytes = d.bytes;
        for (const auto& r : d.relocs) {
            ds.relocs.push_back(obj::Relocation{
                r.offset,
                r.width_bytes == 4 ? obj::RelocType::Abs32 : obj::RelocType::Abs64,
                r.symbol,
                r.addend,
            });
        }
        out.data_symbols.push_back(std::move(ds));
    }

    // Emit each function with fixpoint branch relaxation
    for (const auto& fn : mod.functions) {
        if (fn.is_extern) {
            out.extern_symbols.push_back(fn.name);
            continue;
        }

        // Align function entry to 16 bytes (NOP fill)
        while ((out.text_bytes.size() % 16) != 0) {
            if constexpr (std::is_same_v<Arch, arch::X86_64>) {
                out.text_bytes.push_back(0x90);
            } else {
                // AArch64 NOP = 0xD503201F
                out.text_bytes.push_back(0x1F);
                out.text_bytes.push_back(0x20);
                out.text_bytes.push_back(0x03);
                out.text_bytes.push_back(0xD5);
            }
        }

        uint64_t fn_start = out.text_bytes.size();
        std::unordered_map<std::string, uint64_t> label_offsets;

        // Track per-instruction short-branch preference and previous encoded length for x86-64 relaxation.
        // Note: `call` has no rel8 form on x86-64 (always 5 bytes: E8 disp32).
        std::vector<std::vector<bool>> use_short(fn.blocks.size());
        std::vector<std::vector<uint64_t>> prev_len(fn.blocks.size());
        for (std::size_t b = 0; b < fn.blocks.size(); ++b) {
            use_short[b].resize(fn.blocks[b].insts.size(), true);
            prev_len[b].assign(fn.blocks[b].insts.size(), 0);
            for (std::size_t ii = 0; ii < fn.blocks[b].insts.size(); ++ii) {
                if (fn.blocks[b].insts[ii].mnemonic == "call") {
                    use_short[b][ii] = false;
                }
            }
        }

        // Fixpoint layout loop (converges in 2-3 iterations for x86-64, 2 for aarch64)
        std::vector<uint8_t> fn_bytes;
        std::vector<obj::Relocation> fn_relocs;
        std::vector<obj::CfiRecord> fn_cfi;
        std::vector<obj::LineRecord> fn_lines;

        for (int iter = 0; iter < 8; ++iter) {
            fn_bytes.clear();
            fn_relocs.clear();
            fn_cfi.clear();
            fn_lines.clear();
            bool changed = false;

            for (std::size_t b = 0; b < fn.blocks.size(); ++b) {
                const auto& blk = fn.blocks[b];
                uint64_t blk_off = fn_bytes.size();
                if (!blk.label.empty()) {
                    auto it = label_offsets.find(blk.label);
                    if (it == label_offsets.end() || it->second != blk_off) {
                        label_offsets[blk.label] = blk_off;
                        changed = true;
                    }
                }

                for (std::size_t ii = 0; ii < blk.insts.size(); ++ii) {
                    const auto& inst = blk.insts[ii];
                    uint64_t inst_off = fn_bytes.size();

                    if (inst.span.is_valid()) {
                        auto lc = sm.line_col(inst.span);
                        if (fn_lines.empty() || fn_lines.back().line != lc.line ||
                            fn_lines.back().file_id != inst.span.file.raw + 1) {
                            fn_lines.push_back(obj::LineRecord{
                                fn_start + inst_off, inst.span.file.raw + 1, lc.line, lc.col,
                            });
                        }
                    }

                    // Determine local branch displacement if target is a label inside this function
                    std::optional<int64_t> local_disp;
                    for (const auto& op : inst.ops) {
                        if (auto* lbl = std::get_if<LabelOp>(&op)) {
                            if (auto it = label_offsets.find(lbl->name); it != label_offsets.end()) {
                                if constexpr (std::is_same_v<Arch, arch::X86_64>) {
                                    auto default_len = [&](bool is_short) -> uint64_t {
                                        if (inst.mnemonic == "call") return 5;
                                        if (is_short) return 2;
                                        return (inst.mnemonic == "jmp") ? 5 : 6;
                                    };
                                    uint64_t est_len = prev_len[b][ii] > 0
                                                           ? prev_len[b][ii]
                                                           : default_len(use_short[b][ii]);
                                    int64_t d = static_cast<int64_t>(it->second) -
                                                static_cast<int64_t>(inst_off + est_len);
                                    if (use_short[b][ii] && !fits_signed<8>(d)) {
                                        use_short[b][ii] = false;
                                        changed = true;
                                        est_len = default_len(false);
                                    }
                                    local_disp = static_cast<int64_t>(it->second) -
                                                 static_cast<int64_t>(inst_off + est_len);
                                } else {
                                    local_disp = static_cast<int64_t>(it->second) -
                                                 static_cast<int64_t>(inst_off);
                                }
                            }
                        }
                    }

                    // Encode instruction
                    if constexpr (std::is_same_v<Arch, arch::X86_64>) {
                        auto enc = arch::x86_64::encode_inst(inst, diag, local_disp, use_short[b][ii]);
                        if (!enc.has_value()) return unexpected(enc.error());
                        if (prev_len[b][ii] != enc->bytes.size()) {
                            prev_len[b][ii] = enc->bytes.size();
                            changed = true;
                        }
                        for (const auto& r : enc->relocs) {
                            fn_relocs.push_back(obj::Relocation{
                                fn_start + inst_off + r.offset,
                                r.kind == arch::x86_64::RelocKind::PC32
                                    ? obj::RelocType::X86_PC32
                                    : obj::RelocType::Abs64,
                                r.symbol,
                                r.addend,
                            });
                        }
                        fn_bytes.insert(fn_bytes.end(), enc->bytes.begin(), enc->bytes.end());
                    } else {
                        auto enc = arch::aarch64::encode_inst(inst, diag, local_disp);
                        if (!enc.has_value()) return unexpected(enc.error());
                        for (const auto& r : enc->relocs) {
                            obj::RelocType rt = obj::RelocType::Arm64_Call26;
                            switch (r.kind) {
                                case arch::aarch64::RelocKind::Call26: rt = obj::RelocType::Arm64_Call26; break;
                                case arch::aarch64::RelocKind::Jump26: rt = obj::RelocType::Arm64_Jump26; break;
                                case arch::aarch64::RelocKind::CondBr19: rt = obj::RelocType::Arm64_CondBr19; break;
                                case arch::aarch64::RelocKind::AdrPrelPgHi21: rt = obj::RelocType::Arm64_Adrp21; break;
                                case arch::aarch64::RelocKind::AddAbsLo12: rt = obj::RelocType::Arm64_AddLo12; break;
                                default: break;
                            }
                            fn_relocs.push_back(obj::Relocation{
                                fn_start + inst_off + r.offset, rt, r.symbol, r.addend,
                            });
                        }
                        fn_bytes.insert(fn_bytes.end(), enc->bytes.begin(), enc->bytes.end());
                    }

                    if (inst.cfi.kind != CfiKind::None) {
                        fn_cfi.push_back(obj::CfiRecord{fn_bytes.size(), inst.cfi});
                    }
                }
            }

            if (!changed && iter > 0) {
                break;
            }
        }

        // Always validate that no local `.label` escaped unresolved after layout convergence.
        for (const auto& r : fn_relocs) {
            if (!r.symbol.empty() && r.symbol[0] == '.') {
                return unexpected(diag.error(
                    gen::diag_id(gen::DiagCode::E0702), fn.span,
                    std::format("unresolved local label '{}' in function '{}'",
                                r.symbol, fn.name)));
            }
        }

        out.text_bytes.insert(out.text_bytes.end(), fn_bytes.begin(), fn_bytes.end());
        out.text_relocs.insert(out.text_relocs.end(), fn_relocs.begin(), fn_relocs.end());

        obj::FuncRecord frec;
        frec.name = fn.name;
        frec.is_global = fn.is_pub;
        frec.start_offset = fn_start;
        frec.size = fn_bytes.size();
        frec.frame_size = fn.frame_size;
        frec.cfi_ops = std::move(fn_cfi);
        frec.lines = std::move(fn_lines);
        out.functions.push_back(std::move(frec));
    }

    return out;
}

}  // namespace aw::mir
