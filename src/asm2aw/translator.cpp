#include "asm2aw/translator.hpp"

#include "aarch64_isa.hpp"
#include "aarch64_regs.hpp"
#include "core/bits.hpp"
#include "core/overloaded.hpp"
#include "token_table.hpp"
#include "x86_64_isa.hpp"
#include "x86_64_regs.hpp"

#include <algorithm>
#include <charconv>
#include <format>
#include <unordered_map>
#include <unordered_set>

namespace aw::asm2aw {

std::string_view trim_ws(std::string_view s) noexcept {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) {
        s.remove_prefix(1);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
        s.remove_suffix(1);
    }
    return s;
}

std::string to_lower_ascii(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

bool parse_int_literal(std::string_view s, int64_t& out) noexcept {
    s = trim_ws(s);
    if (s.empty()) return false;
    bool neg = false;
    if (s.front() == '-') {
        neg = true;
        s.remove_prefix(1);
    } else if (s.front() == '+') {
        s.remove_prefix(1);
    }
    if (s.empty()) return false;

    int base = 10;
    if (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        base = 16;
        s.remove_prefix(2);
    } else if (s.size() >= 2 && s[0] == '0' && (s[1] == 'b' || s[1] == 'B')) {
        base = 2;
        s.remove_prefix(2);
    }
    if (s.empty()) return false;

    uint64_t val = 0;
    const char* p = s.data();
    const char* end = s.data() + s.size();
    auto r = std::from_chars(p, end, val, base);
    if (r.ec != std::errc{} || r.ptr != end) return false;
    out = neg ? static_cast<int64_t>(0u - val) : static_cast<int64_t>(val);
    return true;
}

bool parse_u32_strict(std::string_view s, uint32_t& out) noexcept {
    if (s.empty()) return false;
    uint32_t val = 0;
    auto r = std::from_chars(s.data(), s.data() + s.size(), val, 10);
    if (r.ec != std::errc{} || r.ptr != s.data() + s.size()) return false;
    out = val;
    return true;
}

bool is_valid_asm_symbol(std::string_view s) noexcept {
    if (s.empty()) return false;
    char c0 = s.front();
    bool start_ok = (c0 >= 'a' && c0 <= 'z') || (c0 >= 'A' && c0 <= 'Z') ||
                    c0 == '_' || c0 == '.' || c0 == '$';
    if (!start_ok) return false;
    for (char c : s) {
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '$';
        if (!ok) return false;
    }
    return true;
}

std::string sanitize_ident(std::string_view raw) {
    std::string out;
    out.reserve(raw.size() + 4);
    for (char c : raw) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_') {
            out.push_back(c);
        } else {
            out.push_back('_');
        }
    }
    if (out.empty() || (out.front() >= '0' && out.front() <= '9')) {
        out.insert(out.begin(), '_');
    }
    // Avoid colliding with asmwise keywords or physical register names
    if (fe::lookup_keyword(out) != fe::TokenKind::Ident ||
        gen::x86_64::parse_reg(out).has_value() ||
        gen::aarch64::parse_reg(out).has_value() ||
        out == "byte" || out == "word" || out == "dword" || out == "qword") {
        out = "sym_" + out;
    }
    return out;
}

std::string sanitize_local_label(std::string_view raw) {
    if (!raw.empty() && raw.front() == '.') raw.remove_prefix(1);
    std::string out;
    out.reserve(raw.size() + 4);
    out.push_back('.');
    if (raw.empty() || (raw.front() >= '0' && raw.front() <= '9')) {
        out.push_back('L');
    }
    for (char c : raw) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_') {
            out.push_back(c);
        } else {
            out.push_back('_');
        }
    }
    if (out == ".") out = ".L";
    return out;
}

std::string_view dialect_name(Dialect d) noexcept {
    switch (d) {
        case Dialect::Auto: return "auto";
        case Dialect::GasAttX86_64: return "gas-att";
        case Dialect::GasIntelX86_64: return "gas-intel";
        case Dialect::GasAArch64: return "gas-aarch64";
    }
    return "auto";
}

bool parse_dialect_name(std::string_view s, Dialect& out) noexcept {
    std::string lo = to_lower_ascii(s);
    if (lo == "auto") { out = Dialect::Auto; return true; }
    if (lo == "gas-att" || lo == "att" || lo == "x86_64-att") { out = Dialect::GasAttX86_64; return true; }
    if (lo == "gas-intel" || lo == "intel" || lo == "x86_64-intel") { out = Dialect::GasIntelX86_64; return true; }
    if (lo == "gas-aarch64" || lo == "aarch64" || lo == "arm64") { out = Dialect::GasAArch64; return true; }
    return false;
}

Dialect detect_dialect(std::string_view src) noexcept {
    if (src.find(".intel_syntax") != std::string_view::npos) {
        return Dialect::GasIntelX86_64;
    }
    // Sample first ~16 KB for architecture heuristics
    std::string_view sample = src.substr(0, std::min<std::size_t>(src.size(), 16384));
    int att_score = 0;
    int intel_score = 0;
    int arm_score = 0;

    auto count_sub = [&](std::string_view needle) {
        int c = 0;
        std::size_t p = 0;
        while ((p = sample.find(needle, p)) != std::string_view::npos) {
            ++c;
            p += needle.size();
        }
        return c;
    };

    att_score += count_sub("%rax") + count_sub("%rsp") + count_sub("%rdi") + count_sub("%rbp") +
                 count_sub("%eax") + count_sub("%rsi") + count_sub("(%r");
    intel_score += count_sub("QWORD PTR") + count_sub("DWORD PTR") + count_sub("qword ptr") +
                   count_sub("dword ptr") + count_sub("OFFSET FLAT:") + count_sub("mov rax,") +
                   count_sub("push rbp");
    arm_score += count_sub("x29, x30") + count_sub("x0, x1") + count_sub("stp\t") + count_sub("stp ") +
                 count_sub("ldp\t") + count_sub("ldp ") + count_sub("adrp\t") + count_sub("adrp ") +
                 count_sub("cbz\t") + count_sub("cbz ") + count_sub("cbnz\t") + count_sub("cbnz ") +
                 count_sub(", #") + count_sub("[sp, #");

    if (arm_score > att_score && arm_score > intel_score) return Dialect::GasAArch64;
    if (intel_score > att_score) return Dialect::GasIntelX86_64;
    return Dialect::GasAttX86_64;
}

namespace {

// Validate x86_64 instruction operand compatibility against asmwise's ISA table.
bool validate_x86_64_inst(const AsmInst& inst, std::string& reason) {
    if (!inst.supported) {
        reason = inst.skip_reason;
        return false;
    }
    // `call` in .aw parses via CallStmt which requires a direct symbol/label target (not reg/mem/imm).
    if (inst.mnemonic == "call") {
        if (inst.ops.size() != 1) {
            reason = "call requires 1 operand";
            return false;
        }
        if (!std::holds_alternative<LabelOp>(inst.ops[0])) {
            reason = "indirect reg/mem/imm call unsupported in asmwise CallStmt";
            return false;
        }
        return true;
    }

    auto descs = gen::x86_64::lookup_mnemonic(inst.mnemonic);
    if (descs.empty()) {
        reason = "mnemonic '" + inst.mnemonic + "' not in x86_64 ISA table";
        return false;
    }

    auto op_matches = [](gen::x86_64::OpClass cls, const AsmOperand& op) -> bool {
        using OC = gen::x86_64::OpClass;
        using RB = gen::x86_64::RegBank;
        if (cls == OC::None) return false;
        if (const auto* r = std::get_if<RegOp>(&op)) {
            auto pr = gen::x86_64::parse_reg(r->name);
            if (!pr.has_value()) return false;
            const auto& info = gen::x86_64::reg_info(*pr);
            switch (cls) {
                case OC::rax: return *pr == gen::x86_64::Reg::RAX;
                case OC::r64: case OC::rm64: return info.bank == RB::Gpr && info.bits == 64;
                case OC::r32: case OC::rm32: return info.bank == RB::Gpr && info.bits == 32;
                case OC::r16: case OC::rm16: return info.bank == RB::Gpr && info.bits == 16;
                case OC::r8: case OC::rm8:
                    return (info.bank == RB::Gpr || info.bank == RB::GprHigh8) && info.bits == 8;
                case OC::xmm: case OC::xmm_m64: case OC::xmm_m32: case OC::xmm_m128:
                    return info.bank == RB::Vec;
                case OC::cl: return *pr == gen::x86_64::Reg::CL;
                default: return false;
            }
        }
        if (const auto* m = std::get_if<MemOp>(&op)) {
            if (!fits_signed<32>(m->disp)) return false;
            // asmwise encoder does not support `[base + sym]` without rip_rel, nor symbol-less `[rip + disp]`
            if (!m->symbol.empty() && !m->rip_rel) return false;
            if (m->rip_rel && m->symbol.empty()) return false;
            if (!m->base.empty() && m->rip_rel) return false;
            if (!m->index.empty() && m->rip_rel) return false;
            uint8_t w = static_cast<uint8_t>(m->width);
            switch (cls) {
                case OC::mem: return true;
                case OC::rm64: return w == 0 || w == 8;
                case OC::rm32: return w == 0 || w == 4;
                case OC::rm16: return w == 0 || w == 2;
                case OC::rm8: return w == 0 || w == 1;
                case OC::xmm_m64: return w == 0 || w == 8;
                case OC::xmm_m32: return w == 0 || w == 4;
                case OC::xmm_m128: return w == 0;
                default: return false;
            }
        }
        if (const auto* im = std::get_if<ImmOp>(&op)) {
            if (!im->symbol.empty()) {
                return cls == OC::imm64 || cls == OC::rel32;
            }
            int64_t v = im->value;
            switch (cls) {
                case OC::imm8: return fits_unsigned<8>(static_cast<uint64_t>(v)) || fits_signed<8>(v);
                case OC::imm8s: return fits_signed<8>(v);
                case OC::imm16: return fits_unsigned<16>(static_cast<uint64_t>(v)) || fits_signed<16>(v);
                case OC::imm32: return fits_unsigned<32>(static_cast<uint64_t>(v)) || fits_signed<32>(v);
                case OC::imm32s: return fits_signed<32>(v);
                case OC::imm64: return true;
                case OC::rel8: return fits_signed<8>(v);
                case OC::rel32: return fits_signed<32>(v);
                default: return false;
            }
        }
        if (std::holds_alternative<LabelOp>(op)) {
            return cls == OC::rel8 || cls == OC::rel32;
        }
        return false;
    };

    for (const auto& d : descs) {
        if (d.op_count != inst.ops.size()) continue;
        // Guard against width mismatch on lock_* atomics whose first operand is OC::mem
        if (inst.mnemonic.starts_with("lock_") && !inst.ops.empty()) {
            if (const auto* m = std::get_if<MemOp>(&inst.ops[0]); m && m->width != MemWidth::None) {
                MemWidth expected = d.rex_w ? MemWidth::Qword : MemWidth::Dword;
                if (m->width != expected) continue;
            }
        }
        bool all_ok = true;
        for (uint8_t i = 0; i < d.op_count; ++i) {
            if (!op_matches(d.ops[i], inst.ops[i])) {
                all_ok = false;
                break;
            }
        }
        if (all_ok) return true;
    }

    reason = "operand combination not supported by x86_64 ISA table for '" + inst.mnemonic + "'";
    return false;
}

// Validate AArch64 instruction operand compatibility against asmwise's ISA table & range limits.
bool validate_aarch64_inst(const AsmInst& inst, std::string& reason) {
    if (!inst.supported) {
        reason = inst.skip_reason;
        return false;
    }
    std::string_view lookup_mn = inst.mnemonic;
    for (std::size_t oi = 0; oi < inst.ops.size(); ++oi) {
        if (const auto* m = std::get_if<MemOp>(&inst.ops[oi])) {
            if (m->pre_index || m->post_index) {
                if (oi == 2 && inst.ops.size() == 3 && inst.mnemonic == "stp" && m->pre_index && !m->post_index) {
                    lookup_mn = "stp_pre";
                } else if (oi == 2 && inst.ops.size() == 3 && inst.mnemonic == "ldp" && m->post_index && !m->pre_index) {
                    lookup_mn = "ldp_post";
                } else {
                    reason = "unsupported pre/post-indexed memory operand on aarch64 '" + inst.mnemonic + "'";
                    return false;
                }
            }
        }
    }
    auto descs = gen::aarch64::lookup_mnemonic(lookup_mn);
    if (descs.empty()) {
        reason = "mnemonic '" + inst.mnemonic + "' not in aarch64 ISA table";
        return false;
    }

    auto op_matches = [](gen::aarch64::OpClass cls, const AsmOperand& op) -> bool {
        using OC = gen::aarch64::OpClass;
        using RB = gen::aarch64::RegBank;
        if (cls == OC::None) return false;
        if (const auto* r = std::get_if<RegOp>(&op)) {
            auto pr = gen::aarch64::parse_reg(r->name);
            if (!pr.has_value()) return false;
            const auto& info = gen::aarch64::reg_info(*pr);
            switch (cls) {
                case OC::x: return info.bits == 64 && (info.bank == RB::Gpr || info.bank == RB::Zero);
                case OC::xsp: return info.bits == 64 && (info.bank == RB::Gpr || info.bank == RB::Sp);
                case OC::w: return info.bits == 32 && (info.bank == RB::Gpr || info.bank == RB::Zero);
                case OC::wsp: return info.bits == 32 && (info.bank == RB::Gpr || info.bank == RB::Sp);
                case OC::d: return info.bank == RB::Fp64;
                case OC::s: return info.bank == RB::Fp32;
                default: return false;
            }
        }
        if (std::holds_alternative<MemOp>(op)) return cls == OC::mem;
        if (const auto* im = std::get_if<ImmOp>(&op)) {
            if (!im->symbol.empty()) return cls == OC::imm12;
            switch (cls) {
                case OC::imm12: return im->value >= 0 && im->value <= 4095;
                case OC::imm16: return im->value >= 0 && im->value <= 65535;
                case OC::imm6: return im->value >= 0 && im->value <= 63;
                default: return false;
            }
        }
        if (std::holds_alternative<LabelOp>(op)) {
            return cls == OC::rel19 || cls == OC::rel26 || cls == OC::rel21;
        }
        if (const auto* sh = std::get_if<ShiftOp>(&op)) {
            if (cls != OC::lsl || sh->kind != "lsl") return false;
            return sh->amount == 0 || sh->amount == 16 || sh->amount == 32 || sh->amount == 48;
        }
        return false;
    };

    for (const auto& d : descs) {
        // Allow optional trailing `lsl #shift` to be omitted on 2-operand movz/movk/movn
        const bool optional_lsl = (d.op_count == 3 && d.ops[2] == gen::aarch64::OpClass::lsl &&
                                   inst.ops.size() == 2);
        if (d.op_count != inst.ops.size() && !optional_lsl) continue;
        bool all_ok = true;
        for (std::size_t i = 0; i < inst.ops.size(); ++i) {
            if (!op_matches(d.ops[i], inst.ops[i])) {
                all_ok = false;
                break;
            }
        }
        if (!all_ok) continue;
        // For 32-bit movz/movk/movn (`w` dst), shift amount must be 0 or 16
        if (inst.ops.size() == 3 && d.ops[0] == gen::aarch64::OpClass::w &&
            d.ops[2] == gen::aarch64::OpClass::lsl) {
            const auto& sh = std::get<ShiftOp>(inst.ops[2]);
            if (sh.amount != 0 && sh.amount != 16) continue;
        }

        // Verify memory offset range constraints enforced by aarch64 encoder
        using EF = gen::aarch64::EncFmt;
        if (d.fmt == EF::LDST_UOFF64 || d.fmt == EF::LDST_UOFF32 ||
            d.fmt == EF::LDST_UOFF16 || d.fmt == EF::LDST_UOFF8) {
            const auto& m = std::get<MemOp>(inst.ops[1]);
            if (m.pre_index || m.post_index) continue;
            uint32_t shift = (d.fmt == EF::LDST_UOFF64) ? 3u
                           : (d.fmt == EF::LDST_UOFF32) ? 2u
                           : (d.fmt == EF::LDST_UOFF16) ? 1u : 0u;
            if (m.disp < 0 || (m.disp & ((1LL << shift) - 1)) != 0 ||
                !fits_unsigned<12>(static_cast<uint64_t>(m.disp >> shift))) {
                continue;
            }
        } else if (d.fmt == EF::LDST_PAIR64) {
            const auto& m = std::get<MemOp>(inst.ops[2]);
            if ((m.disp & 7) != 0 || !fits_signed<7>(m.disp / 8)) continue;
        }
        return true;
    }

    reason = "operand combination/range not supported by aarch64 ISA table for '" + inst.mnemonic + "'";
    return false;
}

// Resolve GAS numeric local labels (1:, 1f, 1b) within each function into unique `.Lnum_<n>_<idx>` names.
void resolve_numeric_labels(AsmFunc& fn) {
    // Map numeric label id -> sorted list of (item_index, synthesized_name)
    std::unordered_map<uint32_t, std::vector<std::pair<std::size_t, std::string>>> defs;
    std::unordered_map<uint32_t, uint32_t> counters;

    for (std::size_t i = 0; i < fn.items.size(); ++i) {
        if (auto* lbl = std::get_if<AsmLabel>(&fn.items[i].kind); lbl && lbl->is_numeric) {
            uint32_t seq = ++counters[lbl->num_id];
            lbl->name = std::format(".Lnum_{}_{}", lbl->num_id, seq);
            lbl->is_numeric = false;
            defs[lbl->num_id].push_back({i, lbl->name});
        }
    }

    for (std::size_t i = 0; i < fn.items.size(); ++i) {
        auto* inst = std::get_if<AsmInst>(&fn.items[i].kind);
        if (!inst) continue;
        for (auto& op : inst->ops) {
            auto* lop = std::get_if<LabelOp>(&op);
            if (!lop || (!lop->is_num_fwd && !lop->is_num_bwd)) continue;
            auto it = defs.find(lop->num_label);
            if (it == defs.end() || it->second.empty()) {
                inst->supported = false;
                inst->skip_reason = "unresolved numeric local label";
                continue;
            }
            const auto& vec = it->second;
            std::string resolved;
            if (lop->is_num_fwd) {
                for (const auto& [idx, name] : vec) {
                    if (idx > i) { resolved = name; break; }
                }
            } else {
                for (auto rit = vec.rbegin(); rit != vec.rend(); ++rit) {
                    if (rit->first < i) { resolved = rit->second; break; }
                }
            }
            if (resolved.empty()) {
                inst->supported = false;
                inst->skip_reason = "unresolved numeric local label direction";
            } else {
                lop->name = std::move(resolved);
                lop->is_local = true;
                lop->is_num_fwd = false;
                lop->is_num_bwd = false;
            }
        }
    }
}

std::string format_x86_mem(const MemOp& m) {
    std::string prefix;
    switch (m.width) {
        case MemWidth::Byte: prefix = "byte "; break;
        case MemWidth::Word: prefix = "word "; break;
        case MemWidth::Dword: prefix = "dword "; break;
        case MemWidth::Qword: prefix = "qword "; break;
        case MemWidth::None: break;
    }

    std::string inner;
    auto append_term = [&](const std::string& t) {
        if (!inner.empty()) inner += " + ";
        inner += t;
    };

    if (m.rip_rel) {
        append_term("rip");
        if (!m.symbol.empty()) {
            append_term(m.symbol);
        }
    } else {
        if (!m.base.empty()) append_term(m.base);
        if (!m.index.empty()) {
            if (m.scale > 1) append_term(std::format("{}*{}", m.index, m.scale));
            else append_term(m.index);
        }
    }
    if (m.disp != 0 || inner.empty()) {
        if (inner.empty()) {
            inner = std::format("{}", m.disp);
        } else if (m.disp > 0) {
            inner += std::format(" + {}", m.disp);
        } else {
            inner += std::format(" - {}", -static_cast<uint64_t>(m.disp));
        }
    }
    return std::format("{}[{}]", prefix, inner);
}

std::string format_arm_mem(const MemOp& m) {
    if (m.pre_index) {
        return std::format("[{}, #{}]!", m.base, m.disp);
    }
    if (m.post_index) {
        return std::format("[{}], #{}", m.base, m.post_imm);
    }
    if (m.disp != 0) {
        return std::format("[{}, #{}]", m.base, m.disp);
    }
    return std::format("[{}]", m.base);
}

}  // namespace

TranslateResult translate(std::string_view src, const TranslateOptions& opts) {
    return translate_files(std::span<const std::string_view>(&src, 1), opts);
}

TranslateResult translate_files(std::span<const std::string_view> sources,
                                const TranslateOptions& opts) {
    TranslateResult res;
    AsmModule mod;
    std::size_t total_src_bytes = 0;
    bool have_arch = false;

    for (std::string_view src : sources) {
        total_src_bytes += src.size();
        Dialect dialect = (opts.dialect == Dialect::Auto) ? detect_dialect(src) : opts.dialect;
        Arch file_arch = (dialect == Dialect::GasAArch64) ? Arch::AArch64 : Arch::X86_64;
        if (have_arch && file_arch != mod.arch) {
            res.ok = false;
            res.error = "cannot mix x86_64 and aarch64 inputs in a single asm2aw module";
            return res;
        }
        have_arch = true;

        std::unique_ptr<DialectParser> parser;
        switch (dialect) {
            case Dialect::GasAttX86_64:
                parser = make_gas_x86_64_parser(false);
                break;
            case Dialect::GasIntelX86_64:
                parser = make_gas_x86_64_parser(true);
                break;
            case Dialect::GasAArch64:
                parser = make_gas_aarch64_parser();
                break;
            case Dialect::Auto:
                parser = make_gas_x86_64_parser(false);
                break;
        }
        parser->parse(src, mod, res.stats, res.warnings);
    }

    // Deduplicate and sanitize function names
    std::unordered_map<std::string, std::string> fn_name_map;
    std::unordered_set<std::string> used_top_names;
    for (auto& fn : mod.functions) {
        std::string base = sanitize_ident(fn.name);
        std::string unique = base;
        uint32_t suffix = 1;
        while (used_top_names.contains(unique)) {
            unique = std::format("{}_{}", base, ++suffix);
        }
        used_top_names.insert(unique);
        fn_name_map[fn.name] = unique;
        fn.name = std::move(unique);
    }

    // Resolve numeric labels & collect local labels per function, then validate all instructions
    std::unordered_set<std::string> extern_fns;
    std::unordered_set<std::string> static_stubs;
    std::unordered_map<std::string, std::string> data_sym_map;

    auto register_data_sym = [&](const std::string& raw) -> std::string {
        if (auto it = data_sym_map.find(raw); it != data_sym_map.end()) return it->second;
        std::string base = sanitize_ident(raw);
        std::string s = base;
        uint32_t k = 1;
        while (used_top_names.contains(s)) {
            s = (k == 1) ? ("dat_" + base) : std::format("dat_{}_{}", base, k);
            ++k;
        }
        used_top_names.insert(s);
        data_sym_map[raw] = s;
        static_stubs.insert(s);
        return s;
    };

    auto register_extern_fn = [&](const std::string& raw) -> std::string {
        if (auto it = fn_name_map.find(raw); it != fn_name_map.end()) return it->second;
        std::string base = sanitize_ident(raw);
        std::string s = base;
        uint32_t k = 1;
        while (used_top_names.contains(s)) {
            s = std::format("ext_{}_{}", base, ++k);
        }
        used_top_names.insert(s);
        fn_name_map[raw] = s;
        extern_fns.insert(s);
        return s;
    };

    // Per-function local label maps (raw -> sanitized `.label`)
    std::vector<std::unordered_map<std::string, std::string>> fn_local_labels(mod.functions.size());

    for (std::size_t fi = 0; fi < mod.functions.size(); ++fi) {
        auto& fn = mod.functions[fi];
        resolve_numeric_labels(fn);

        auto& lmap = fn_local_labels[fi];
        std::unordered_set<std::string> used_locals;
        for (auto& item : fn.items) {
            if (auto* lbl = std::get_if<AsmLabel>(&item.kind)) {
                std::string san = sanitize_local_label(lbl->name);
                std::string uniq = san;
                uint32_t k = 1;
                while (used_locals.contains(uniq)) {
                    uniq = std::format("{}_{}", san, ++k);
                }
                used_locals.insert(uniq);
                lmap[lbl->name] = uniq;
                lbl->name = uniq;
            }
        }

        // Validate every instruction and collect external / static symbol references
        for (auto& item : fn.items) {
            auto* inst = std::get_if<AsmInst>(&item.kind);
            if (!inst) continue;

            std::string reason;
            bool valid = (mod.arch == Arch::X86_64)
                             ? validate_x86_64_inst(*inst, reason)
                             : validate_aarch64_inst(*inst, reason);
            if (!valid) {
                inst->supported = false;
                inst->skip_reason = std::move(reason);
                if (opts.strict) {
                    res.ok = false;
                    res.error = std::format("unsupported instruction '{}': {}", inst->raw_line, inst->skip_reason);
                    return res;
                }
                ++res.stats.insts_skipped;
                continue;
            }

            // Ensure branch local labels exist in this function, otherwise treat as external function or skip
            bool op_ok = true;
            for (auto& op : inst->ops) {
                if (auto* lop = std::get_if<LabelOp>(&op)) {
                    if (auto it = lmap.find(lop->name); it != lmap.end()) {
                        lop->name = it->second;
                        lop->is_local = true;
                    } else if (lop->is_local) {
                        // Local label target missing (e.g., defined in another function or stripped section)
                        op_ok = false;
                        inst->skip_reason = "unresolved local label '" + lop->name + "'";
                        break;
                    } else if (inst->mnemonic == "adrp" || inst->mnemonic == "adr") {
                        lop->name = register_data_sym(lop->name);
                        lop->is_local = false;
                    } else {
                        // Direct call / tail-call / cross-function branch target -> external symbol
                        lop->name = register_extern_fn(lop->name);
                        lop->is_local = false;
                    }
                } else if (auto* m = std::get_if<MemOp>(&op)) {
                    if (!m->symbol.empty()) {
                        m->symbol = register_data_sym(m->symbol);
                    }
                } else if (auto* im = std::get_if<ImmOp>(&op)) {
                    if (!im->symbol.empty()) {
                        im->symbol = register_data_sym(im->symbol);
                    }
                }
            }

            if (!op_ok) {
                inst->supported = false;
                if (opts.strict) {
                    res.ok = false;
                    res.error = std::format("unsupported instruction '{}': {}", inst->raw_line, inst->skip_reason);
                    return res;
                }
                ++res.stats.insts_skipped;
                continue;
            }

            ++res.stats.insts_translated;
            if (inst->normalized) ++res.stats.insts_normalized;
        }
    }

    // Determine ABI name for emitted functions
    gen::AbiKind abi = opts.abi;
    if (!opts.abi_explicit) {
        abi = (mod.arch == Arch::AArch64) ? gen::AbiKind::aapcs64 : gen::AbiKind::sysv64;
    }
    std::string_view abi_str = gen::abi_desc(abi).name;

    // Emit .aw output
    std::string& out = res.aw_source;
    out.reserve(total_src_bytes + 4096);

    if (opts.preserve_comments) {
        out += std::format("// Generated by asm2aw (dialect: {}, arch: {})\n",
                           dialect_name(mod.detected_dialect),
                           mod.arch == Arch::AArch64 ? "aarch64" : "x86_64");
        if (!opts.source_name.empty()) {
            out += std::format("// Source: {}\n", opts.source_name);
        }
        out += "\n";
    }

    // Emit external function declarations (sorted for determinism)
    std::vector<std::string> sorted_externs(extern_fns.begin(), extern_fns.end());
    std::sort(sorted_externs.begin(), sorted_externs.end());
    for (const auto& ef : sorted_externs) {
        out += std::format("extern fn {}() abi({})\n", ef, abi_str);
    }
    if (!sorted_externs.empty()) out += "\n";

    // Emit static symbol stubs for referenced data symbols (sorted for determinism)
    std::vector<std::string> sorted_statics(static_stubs.begin(), static_stubs.end());
    std::sort(sorted_statics.begin(), sorted_statics.end());
    for (const auto& st : sorted_statics) {
        out += std::format("static {}: u64 = 0\n", st);
    }
    if (!sorted_statics.empty()) out += "\n";

    // Emit functions
    for (const auto& fn : mod.functions) {
        ++res.stats.functions_emitted;
        out += std::format("{}fn {}() abi({}) unchecked(all) {{\n",
                           fn.is_global ? "pub " : "", fn.name, abi_str);

        for (const auto& item : fn.items) {
            if (const auto* lbl = std::get_if<AsmLabel>(&item.kind)) {
                out += std::format("{}:\n", lbl->name);
                continue;
            }
            const auto& inst = std::get<AsmInst>(item.kind);
            if (!inst.supported) {
                if (opts.preserve_comments) {
                    out += std::format("    // [asm2aw skipped: {}] {}\n",
                                       inst.skip_reason, inst.raw_line);
                }
                continue;
            }

            // Format operands
            std::string line = "    " + inst.mnemonic;
            for (std::size_t i = 0; i < inst.ops.size(); ++i) {
                line += (i == 0) ? " " : ", ";
                const auto& op = inst.ops[i];
                match(
                    op,
                    [&](const RegOp& r) { line += r.name; },
                    [&](const ImmOp& im) {
                        if (!im.symbol.empty()) {
                            line += "&" + im.symbol;
                        } else if (mod.arch == Arch::AArch64) {
                            line += std::format("#{}", im.value);
                        } else {
                            line += std::format("{}", im.value);
                        }
                    },
                    [&](const LabelOp& l) { line += l.name; },
                    [&](const MemOp& m) {
                        if (mod.arch == Arch::AArch64) {
                            line += format_arm_mem(m);
                        } else {
                            line += format_x86_mem(m);
                        }
                    },
                    [&](const ShiftOp& sh) {
                        line += std::format("{} #{}", sh.kind, sh.amount);
                    });
            }
            line.push_back('\n');
            out += line;
        }
        out += "}\n\n";
    }

    return res;
}

}  // namespace aw::asm2aw
