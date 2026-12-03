#pragma once

#include "arch/aarch64/encode.hpp"
#include "arch/x86_64/encode.hpp"
#include "core/diag.hpp"
#include "core/intern.hpp"
#include "core/source.hpp"
#include "diag_table.hpp"
#include "mir/mir.hpp"
#include "obj/object.hpp"

#include <cstdint>
#include <cstring>
#include <format>
#include <limits>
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

    out.source_files.reserve(sm.file_count());
    for (uint32_t i = 0; i < sm.file_count(); ++i) {
        out.source_files.push_back(obj::SourceFileEntry{
            i + 1, std::string(sm.file(FileId{i}).path()),
        });
    }

    // Collect data symbols
    out.data_symbols.reserve(mod.data_items.size());
    for (const auto& d : mod.data_items) {
        obj::DataSymbol ds;
        ds.name = d.name;
        ds.section = d.section;
        ds.is_global = d.is_pub;
        ds.align = d.align;
        ds.bytes = d.bytes;
        ds.relocs.reserve(d.relocs.size());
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

    std::size_t est_insts = 0;
    for (const auto& fn : mod.functions) {
        if (fn.is_extern) continue;
        for (const auto& b : fn.blocks) est_insts += b.insts.size();
    }
    out.text_bytes.reserve(est_insts * 5 + mod.functions.size() * 16);
    out.functions.reserve(mod.functions.size());

    constexpr uint32_t kNoBlk = std::numeric_limits<uint32_t>::max();

    // Reusable per-function scratch buffers
    std::vector<uint64_t> block_offsets;
    std::vector<uint32_t> blk_inst_base;
    std::vector<uint8_t> fn_bytes;
    std::vector<obj::Relocation> fn_relocs;
    std::vector<obj::CfiRecord> fn_cfi;
    std::vector<obj::LineRecord> fn_lines;

    struct FixedReloc {
        uint32_t offset = 0;
        arch::x86_64::RelocKind kind = arch::x86_64::RelocKind::None;
        std::string_view symbol{};
        int64_t addend = 0;
    };
    struct X86InstSlot {
        uint32_t fixed_off = 0;     // byte offset in fixed_bytes (if target_blk == kNoBlk)
        uint32_t target_blk = kNoBlk;
        uint32_t reloc_start = 0;
        uint8_t reloc_count = 0;
        uint8_t len = 0;
        uint8_t use_short = 0;
        uint8_t is_jmp = 0;
    };
    struct LocalBrRef {
        uint32_t block_idx = 0;
        uint32_t flat_idx = 0;
        uint32_t off_in_block = 0;
    };

    std::vector<uint8_t> fixed_bytes;
    std::vector<FixedReloc> fixed_relocs;
    std::vector<X86InstSlot> x86_slots;
    std::vector<uint32_t> blk_len;
    std::vector<LocalBrRef> local_branches;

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
                out.text_bytes.push_back(0x1F);
                out.text_bytes.push_back(0x20);
                out.text_bytes.push_back(0x03);
                out.text_bytes.push_back(0xD5);
            }
        }

        const uint64_t fn_start = out.text_bytes.size();
        const std::size_t nb = fn.blocks.size();

        blk_inst_base.resize(nb);
        uint32_t total_insts = 0;
        bool has_unresolved_label_target = false;
        bool has_any_local_branch = false;

        for (std::size_t b = 0; b < nb; ++b) {
            blk_inst_base[b] = total_insts;
            total_insts += static_cast<uint32_t>(fn.blocks[b].insts.size());
        }

        for (std::size_t b = 0; b < nb; ++b) {
            for (const auto& inst : fn.blocks[b].insts) {
                for (const auto& op : inst.ops) {
                    if (const auto* lbl = std::get_if<LabelOp>(&op)) {
                        if (lbl->target.is_valid()) {
                            has_any_local_branch = true;
                        } else if (!lbl->name.empty() && lbl->name[0] == '.') {
                            has_unresolved_label_target = true;
                            has_any_local_branch = true;
                        }
                    }
                }
            }
        }

        std::unordered_map<std::string_view, uint32_t> fallback_label_map;
        if (has_unresolved_label_target) {
            fallback_label_map.reserve(nb);
            for (std::size_t b = 0; b < nb; ++b) {
                if (!fn.blocks[b].label.empty()) {
                    fallback_label_map[fn.blocks[b].label] = static_cast<uint32_t>(b);
                }
            }
        }

        auto resolve_label_block = [&](const LabelOp& lbl) noexcept -> uint32_t {
            if (lbl.target.is_valid() && lbl.target.raw < nb) return lbl.target.raw;
            if (has_unresolved_label_target) {
                if (auto it = fallback_label_map.find(lbl.name); it != fallback_label_map.end()) {
                    return it->second;
                }
            }
            return kNoBlk;
        };

        fn_bytes.clear();
        fn_relocs.clear();
        fn_cfi.clear();
        fn_lines.clear();

        auto append_bytes = [](std::vector<uint8_t>& dst, const uint8_t* src, std::size_t n) {
            if (dst.size() + n > dst.capacity()) {
                dst.reserve(std::max(dst.capacity() * 2, dst.size() + n));
            }
            for (std::size_t i = 0; i < n; ++i) dst.push_back(src[i]);
        };

        if constexpr (std::is_same_v<Arch, arch::AArch64>) {
            // AArch64 fixed 4-byte instructions -> exact block offsets known upfront -> 1 SINGLE PASS!
            block_offsets.resize(nb);
            uint64_t off = 0;
            for (std::size_t b = 0; b < nb; ++b) {
                block_offsets[b] = off;
                off += static_cast<uint64_t>(fn.blocks[b].insts.size()) * 4u;
            }
            fn_bytes.resize(static_cast<std::size_t>(off));
            uint8_t* dst_ptr = fn_bytes.data();
            uint64_t inst_off = 0;
            if (emit_debug_unwind) fn_lines.reserve(total_insts);

            for (std::size_t b = 0; b < nb; ++b) {
                const auto& blk = fn.blocks[b];
                for (std::size_t ii = 0; ii < blk.insts.size(); ++ii) {
                    const auto& inst = blk.insts[ii];

                    if (emit_debug_unwind && inst.span.is_valid()) {
                        auto lc = sm.line_col(inst.span);
                        if (fn_lines.empty() || fn_lines.back().line != lc.line ||
                            fn_lines.back().file_id != inst.span.file.raw + 1) {
                            fn_lines.push_back(obj::LineRecord{
                                fn_start + inst_off, inst.span.file.raw + 1, lc.line, lc.col,
                            });
                        }
                    }

                    std::optional<int64_t> local_disp;
                    if (has_any_local_branch) {
                        for (const auto& op : inst.ops) {
                            if (const auto* lbl = std::get_if<LabelOp>(&op)) {
                                uint32_t tb = resolve_label_block(*lbl);
                                if (tb != kNoBlk) {
                                    local_disp = static_cast<int64_t>(block_offsets[tb]) -
                                                 static_cast<int64_t>(inst_off);
                                }
                            }
                        }
                    }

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
                            fn_start + inst_off + r.offset, rt, std::string(r.symbol), r.addend,
                        });
                    }
                    std::memcpy(dst_ptr + inst_off, enc->bytes.data(), enc->bytes.size());
                    inst_off += enc->bytes.size();

                    if (inst.cfi.kind != CfiKind::None) {
                        fn_cfi.push_back(obj::CfiRecord{inst_off, inst.cfi});
                    }
                }
            }
        } else if (!has_any_local_branch) {
            // x86-64 fast path for functions with NO local branches -> 1 SINGLE PASS!
            fn_bytes.reserve(total_insts * 5 + 16);
            if (emit_debug_unwind) fn_lines.reserve(total_insts);

            for (std::size_t b = 0; b < nb; ++b) {
                const auto& blk = fn.blocks[b];
                for (std::size_t ii = 0; ii < blk.insts.size(); ++ii) {
                    const auto& inst = blk.insts[ii];
                    const uint64_t inst_off = fn_bytes.size();

                    if (emit_debug_unwind && inst.span.is_valid()) {
                        auto lc = sm.line_col(inst.span);
                        if (fn_lines.empty() || fn_lines.back().line != lc.line ||
                            fn_lines.back().file_id != inst.span.file.raw + 1) {
                            fn_lines.push_back(obj::LineRecord{
                                fn_start + inst_off, inst.span.file.raw + 1, lc.line, lc.col,
                            });
                        }
                    }

                    auto enc = arch::x86_64::encode_inst(inst, diag, std::nullopt, false);
                    if (!enc.has_value()) return unexpected(enc.error());
                    for (const auto& r : enc->relocs) {
                        fn_relocs.push_back(obj::Relocation{
                            fn_start + inst_off + r.offset,
                            r.kind == arch::x86_64::RelocKind::PC32
                                ? obj::RelocType::X86_PC32
                                : obj::RelocType::Abs64,
                            std::string(r.symbol),
                            r.addend,
                        });
                    }
                    append_bytes(fn_bytes, enc->bytes.data(), enc->bytes.size());
                    if (inst.cfi.kind != CfiKind::None) {
                        fn_cfi.push_back(obj::CfiRecord{fn_bytes.size(), inst.cfi});
                    }
                }
            }
        } else {
            // x86-64 with local branches:
            // Step 1: Pre-encode every position-independent (non-local-branch) instruction ONCE,
            // tracking per-block initial lengths and each local branch's offset within its block.
            fixed_bytes.clear();
            fixed_bytes.reserve(total_insts * 5 + 16);
            fixed_relocs.clear();
            x86_slots.resize(total_insts);
            blk_len.resize(nb);
            local_branches.clear();

            for (std::size_t b = 0; b < nb; ++b) {
                const auto& blk = fn.blocks[b];
                const uint32_t base = blk_inst_base[b];
                uint32_t off_in_blk = 0;
                for (std::size_t ii = 0; ii < blk.insts.size(); ++ii) {
                    const auto& inst = blk.insts[ii];
                    const uint32_t flat_idx = base + static_cast<uint32_t>(ii);
                    auto& slot = x86_slots[flat_idx];
                    slot = X86InstSlot{};

                    uint32_t target_blk = kNoBlk;
                    for (const auto& op : inst.ops) {
                        if (const auto* lbl = std::get_if<LabelOp>(&op)) {
                            uint32_t tb = resolve_label_block(*lbl);
                            if (tb != kNoBlk) {
                                target_blk = tb;
                                break;
                            }
                        }
                    }

                    if (target_blk != kNoBlk) {
                        slot.target_blk = target_blk;
                        bool is_call = (inst.mnemonic == "call");
                        bool is_jmp = (inst.mnemonic == "jmp");
                        slot.is_jmp = is_jmp ? 1 : 0;
                        slot.use_short = is_call ? 0 : 1;
                        slot.len = is_call ? 5 : 2;
                        local_branches.push_back(LocalBrRef{
                            static_cast<uint32_t>(b), flat_idx, off_in_blk,
                        });
                    } else {
                        auto enc = arch::x86_64::encode_inst(inst, diag, std::nullopt, false);
                        if (!enc.has_value()) return unexpected(enc.error());
                        slot.fixed_off = static_cast<uint32_t>(fixed_bytes.size());
                        slot.len = static_cast<uint8_t>(enc->bytes.size());
                        slot.reloc_start = static_cast<uint32_t>(fixed_relocs.size());
                        slot.reloc_count = static_cast<uint8_t>(enc->relocs.size());
                        append_bytes(fixed_bytes, enc->bytes.data(), enc->bytes.size());
                        for (const auto& r : enc->relocs) {
                            fixed_relocs.push_back(FixedReloc{r.offset, r.kind, r.symbol, r.addend});
                        }
                    }
                    off_in_blk += slot.len;
                }
                blk_len[b] = off_in_blk;
            }

            // Step 2: Optimal monotonic branch relaxation (Szymanski-style, O(nb + n_branches)/pass).
            // Each short branch transitions use_short 1 -> 0 at most once, so convergence is guaranteed.
            block_offsets.resize(nb);
            uint64_t final_fn_len = 0;
            while (true) {
                uint64_t cur_off = 0;
                for (std::size_t b = 0; b < nb; ++b) {
                    block_offsets[b] = cur_off;
                    cur_off += blk_len[b];
                }
                final_fn_len = cur_off;

                bool relaxed = false;
                for (std::size_t bi = 0; bi < local_branches.size(); ++bi) {
                    const auto& br = local_branches[bi];
                    auto& slot = x86_slots[br.flat_idx];
                    if (!slot.use_short) continue;

                    const uint64_t inst_off = block_offsets[br.block_idx] + br.off_in_block;
                    const int64_t d = static_cast<int64_t>(block_offsets[slot.target_blk]) -
                                      static_cast<int64_t>(inst_off + slot.len);
                    if (!fits_signed<8>(d)) {
                        const uint8_t new_len = slot.is_jmp ? 5 : 6;
                        const uint32_t delta = static_cast<uint32_t>(new_len - slot.len);
                        slot.use_short = 0;
                        slot.len = new_len;
                        blk_len[br.block_idx] += delta;
                        relaxed = true;
                    }
                }
                if (!relaxed) break;
                // Recompute off_in_block cleanly for any block containing multiple local branches.
                for (std::size_t bi = 0; bi < local_branches.size(); ++bi) {
                    if (bi + 1 < local_branches.size() &&
                        local_branches[bi + 1].block_idx == local_branches[bi].block_idx) {
                        const uint32_t blk_i = local_branches[bi].block_idx;
                        const uint32_t base = blk_inst_base[blk_i];
                        uint32_t off = 0;
                        uint32_t cursor = base;
                        std::size_t j = bi;
                        while (j < local_branches.size() && local_branches[j].block_idx == blk_i) {
                            while (cursor < local_branches[j].flat_idx) {
                                off += x86_slots[cursor++].len;
                            }
                            local_branches[j].off_in_block = off;
                            ++j;
                        }
                        bi = j - 1;
                    }
                }
            }

            // Step 3: Single final assembly pass — copy pre-encoded bytes, encode ONLY local branches!
            fn_bytes.resize(static_cast<std::size_t>(final_fn_len));
            uint8_t* dst_ptr = fn_bytes.data();
            uint64_t inst_off = 0;
            if (emit_debug_unwind) fn_lines.reserve(total_insts);

            for (std::size_t b = 0; b < nb; ++b) {
                const auto& blk = fn.blocks[b];
                const uint32_t base = blk_inst_base[b];
                for (std::size_t ii = 0; ii < blk.insts.size(); ++ii) {
                    const auto& inst = blk.insts[ii];
                    const auto& slot = x86_slots[base + ii];

                    if (emit_debug_unwind && inst.span.is_valid()) {
                        auto lc = sm.line_col(inst.span);
                        if (fn_lines.empty() || fn_lines.back().line != lc.line ||
                            fn_lines.back().file_id != inst.span.file.raw + 1) {
                            fn_lines.push_back(obj::LineRecord{
                                fn_start + inst_off, inst.span.file.raw + 1, lc.line, lc.col,
                            });
                        }
                    }

                    if (slot.target_blk == kNoBlk) {
                        std::memcpy(dst_ptr + inst_off, fixed_bytes.data() + slot.fixed_off, slot.len);
                        for (uint8_t ri = 0; ri < slot.reloc_count; ++ri) {
                            const auto& r = fixed_relocs[slot.reloc_start + ri];
                            fn_relocs.push_back(obj::Relocation{
                                fn_start + inst_off + r.offset,
                                r.kind == arch::x86_64::RelocKind::PC32
                                    ? obj::RelocType::X86_PC32
                                    : obj::RelocType::Abs64,
                                std::string(r.symbol),
                                r.addend,
                            });
                        }
                    } else {
                        int64_t disp = static_cast<int64_t>(block_offsets[slot.target_blk]) -
                                       static_cast<int64_t>(inst_off + slot.len);
                        auto enc = arch::x86_64::encode_inst(inst, diag, disp, slot.use_short != 0);
                        if (!enc.has_value()) return unexpected(enc.error());
                        if (enc->bytes.size() != slot.len) {
                            return unexpected(diag.error(
                                gen::diag_id(gen::DiagCode::E0700), inst.span,
                                std::format("internal layout length mismatch for '{}': expected {}, got {}",
                                            inst.mnemonic, slot.len, enc->bytes.size())));
                        }
                        std::memcpy(dst_ptr + inst_off, enc->bytes.data(), slot.len);
                        for (const auto& r : enc->relocs) {
                            fn_relocs.push_back(obj::Relocation{
                                fn_start + inst_off + r.offset,
                                r.kind == arch::x86_64::RelocKind::PC32
                                    ? obj::RelocType::X86_PC32
                                    : obj::RelocType::Abs64,
                                std::string(r.symbol),
                                r.addend,
                            });
                        }
                    }
                    inst_off += slot.len;

                    if (inst.cfi.kind != CfiKind::None) {
                        fn_cfi.push_back(obj::CfiRecord{inst_off, inst.cfi});
                    }
                }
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
