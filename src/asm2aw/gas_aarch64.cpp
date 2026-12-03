#include "asm2aw/preprocess.hpp"
#include "asm2aw/translator.hpp"

#include "aarch64_isa.hpp"
#include "aarch64_regs.hpp"

#include <algorithm>
#include <unordered_set>

namespace aw::asm2aw {

namespace {

inline bool is_digit(char c) noexcept { return c >= '0' && c <= '9'; }

inline std::string_view lower_short(std::string_view s, char (&buf)[64]) noexcept {
    if (s.size() > 64) return {};
    for (std::size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        buf[i] = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
    }
    return std::string_view{buf, s.size()};
}

bool is_all_digits(std::string_view s) noexcept {
    if (s.empty()) return false;
    for (char c : s) {
        if (!is_digit(c)) return false;
    }
    return true;
}

bool is_numeric_label_ref(std::string_view s, uint32_t& num, bool& is_fwd) noexcept {
    if (s.size() < 2) return false;
    char tail = s.back();
    if (tail != 'f' && tail != 'b' && tail != 'F' && tail != 'B') return false;
    uint32_t val = 0;
    if (!parse_u32_strict(s.substr(0, s.size() - 1), val)) return false;
    num = val;
    is_fwd = (tail == 'f' || tail == 'F');
    return true;
}

std::string_view lookup_arm_reg_canon(std::string_view raw) noexcept {
    char buf[64];
    std::string_view r = lower_short(trim_ws(raw), buf);
    if (r.empty()) return {};
    if (r == "lr") return "x30";
    if (r == "fp") return "x29";
    if (auto pr = gen::aarch64::parse_reg(r)) {
        return gen::aarch64::reg_info(*pr).name;
    }
    return {};
}

std::string_view lookup_arm_base_reg_canon(std::string_view raw) noexcept {
    char buf[64];
    std::string_view r = lower_short(trim_ws(raw), buf);
    if (r.empty()) return {};
    if (r == "lr") r = "x30";
    else if (r == "fp") r = "x29";
    if (auto pr = gen::aarch64::parse_reg(r)) {
        const auto& info = gen::aarch64::reg_info(*pr);
        if (info.bits == 64 &&
            (info.bank == gen::aarch64::RegBank::Gpr || info.bank == gen::aarch64::RegBank::Sp)) {
            return info.name;
        }
    }
    return {};
}

std::string_view strip_aarch64_comments(std::string_view line, bool& in_block_comment,
                                        bool semi_is_comment, std::string& scratch) {
    auto trimmed = trim_ws(line);
    if (!in_block_comment && !trimmed.empty() &&
        (trimmed.front() == '#' || trimmed.front() == ';')) {
        return {};
    }

    if (!in_block_comment) {
        const char* p = line.data();
        const std::size_t n = line.size();
        bool need_slow = false;
        std::size_t cut = n;
        for (std::size_t i = 0; i < n; ++i) {
            char c = p[i];
            if (c == '"') { need_slow = true; break; }
            if (semi_is_comment && c == ';') { cut = i; break; }
            if (c == '/' && i + 1 < n) {
                if (p[i + 1] == '/') { cut = i; break; }
                if (p[i + 1] == '*') { need_slow = true; break; }
            }
        }
        if (!need_slow) return line.substr(0, cut);
    }

    scratch.clear();
    scratch.reserve(line.size());
    bool in_str = false;
    for (std::size_t i = 0; i < line.size(); ++i) {
        char c = line[i];
        if (in_block_comment) {
            if (c == '*' && i + 1 < line.size() && line[i + 1] == '/') {
                in_block_comment = false;
                ++i;
            }
            continue;
        }
        if (in_str) {
            scratch.push_back(c);
            if (c == '\\' && i + 1 < line.size()) scratch.push_back(line[++i]);
            else if (c == '"') in_str = false;
            continue;
        }
        if (c == '"') {
            in_str = true;
            scratch.push_back(c);
            continue;
        }
        if (c == '/' && i + 1 < line.size() && line[i + 1] == '*') {
            in_block_comment = true;
            ++i;
            continue;
        }
        if (c == '/' && i + 1 < line.size() && line[i + 1] == '/') {
            break;
        }
        if (semi_is_comment && c == ';') {
            break;
        }
        scratch.push_back(c);
    }
    return scratch;
}

void split_stmts(std::string_view s, std::vector<std::string_view>& out) {
    out.clear();
    if (s.find(';') == std::string_view::npos) {
        auto t = trim_ws(s);
        if (!t.empty()) out.push_back(t);
        return;
    }
    bool in_str = false;
    std::size_t start = 0;
    for (std::size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (in_str) {
            if (c == '\\' && i + 1 < s.size()) ++i;
            else if (c == '"') in_str = false;
            continue;
        }
        if (c == '"') in_str = true;
        else if (c == ';') {
            auto p = trim_ws(s.substr(start, i - start));
            if (!p.empty()) out.push_back(p);
            start = i + 1;
        }
    }
    auto tail = trim_ws(s.substr(start));
    if (!tail.empty()) out.push_back(tail);
}

void split_ops(std::string_view s, std::vector<std::string_view>& out) {
    out.clear();
    int bracket = 0;
    int paren = 0;
    bool in_str = false;
    std::size_t start = 0;
    for (std::size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (in_str) {
            if (c == '\\' && i + 1 < s.size()) ++i;
            else if (c == '"') in_str = false;
            continue;
        }
        if (c == '"') in_str = true;
        else if (c == '[') ++bracket;
        else if (c == ']') { if (bracket > 0) --bracket; }
        else if (c == '(') ++paren;
        else if (c == ')') { if (paren > 0) --paren; }
        else if (c == ',' && bracket == 0 && paren == 0) {
            out.push_back(trim_ws(s.substr(start, i - start)));
            start = i + 1;
        }
    }
    auto tail = trim_ws(s.substr(start));
    if (!tail.empty()) out.push_back(tail);
}

bool is_arm_branch(std::string_view m) noexcept {
    return m == "b" || m == "bl" || m == "cbz" || m == "cbnz" || m.starts_with("b.");
}

std::string_view normalize_arm_mnemonic(std::string_view raw_mn, bool& normalized, AsmModule& mod) {
    char buf[64];
    std::string_view m = lower_short(raw_mn, buf);
    if (m.empty()) return mod.intern(to_lower_ascii(raw_mn));

    static constexpr std::pair<std::string_view, std::string_view> kCondAliases[] = {
        {"beq", "b.eq"}, {"bne", "b.ne"}, {"bcs", "b.cs"}, {"bhs", "b.hs"},
        {"bcc", "b.cc"}, {"blo", "b.lo"}, {"bmi", "b.mi"}, {"bpl", "b.pl"},
        {"bvs", "b.vs"}, {"bvc", "b.vc"}, {"bhi", "b.hi"}, {"bls", "b.ls"},
        {"bge", "b.ge"}, {"blt", "b.lt"}, {"bgt", "b.gt"}, {"ble", "b.le"},
    };
    if (m.size() == 3 && m[0] == 'b') {
        for (const auto& [alias, canon] : kCondAliases) {
            if (m == alias) {
                normalized = true;
                return canon;
            }
        }
    }
    if (auto descs = gen::aarch64::lookup_mnemonic(m); !descs.empty()) {
        return descs[0].mnemonic;
    }
    return mod.intern(m);
}

class GasAArch64Parser final : public DialectParser {
public:
    void parse(std::string_view raw_src, AsmModule& mod, const TranslateOptions& opts,
               TranslateStats& stats, std::vector<std::string>& warnings) override {
        mod.arch = Arch::AArch64;
        mod.detected_dialect = Dialect::GasAArch64;

        auto pp = preprocess_source(raw_src, Dialect::GasAArch64, opts);
        std::string_view src = pp.text;

        // Pre-detect Apple Darwin Mach-O files so early trailing `;` comments are stripped cleanly
        {
            std::string_view head = src.substr(0, std::min<std::size_t>(src.size(), 4096));
            if (head.find("__TEXT,") != std::string_view::npos ||
                head.find(".subsections_via_symbols") != std::string_view::npos ||
                head.find(".private_extern") != std::string_view::npos ||
                head.find(".build_version") != std::string_view::npos) {
                mod.detected_os = TargetOs::MacOS;
            }
        }

        constexpr std::size_t kNone = ~std::size_t{0};
        std::unordered_set<std::string_view> globals;
        std::unordered_set<std::string_view> func_syms;
        bool in_text = true;
        std::string_view cur_data_sec = ".rodata";
        bool cur_data_mut = false;
        bool in_block_comment = false;
        std::size_t cur_fn_idx = kNone;
        std::size_t cur_data_idx = kNone;
        const bool keep_raw = opts.preserve_comments || opts.strict;

        std::string comment_scratch;
        std::vector<std::string_view> stmts;
        std::vector<std::string_view> raw_ops;
        std::vector<std::string_view> mem_parts;
        stmts.reserve(4);
        raw_ops.reserve(4);
        mem_parts.reserve(4);

        auto ensure_fn = [&](std::string_view name, bool is_glob) {
            std::string_view interned = mod.intern(name);
            AsmFunc fn;
            fn.name = interned;
            fn.is_global = is_glob || globals.contains(interned);
            cur_fn_idx = mod.functions.size();
            mod.functions.push_back(std::move(fn));
        };

        auto is_darwin_local = [](std::string_view lbl) noexcept {
            if (lbl.size() >= 2 && lbl[0] == 'L' &&
                (lbl[1] == 'B' || lbl[1] == '_' || is_digit(lbl[1]))) {
                return true;
            }
            if (lbl.starts_with("Ltmp") || lbl.starts_with("l_")) return true;
            return false;
        };

        std::size_t pos = 0;
        while (pos < src.size()) {
            std::size_t nl = src.find('\n', pos);
            std::string_view raw_line =
                (nl == std::string_view::npos) ? src.substr(pos) : src.substr(pos, nl - pos);
            pos = (nl == std::string_view::npos) ? src.size() : nl + 1;
            ++stats.lines_read;

            if (!raw_line.empty() && raw_line.back() == '\r') raw_line.remove_suffix(1);
            std::string_view cleaned = strip_aarch64_comments(
                raw_line, in_block_comment, mod.detected_os == TargetOs::MacOS, comment_scratch);
            if (cleaned.empty()) continue;

            split_stmts(cleaned, stmts);
            for (std::string_view stmt : stmts) {
                stmt = trim_ws(stmt);
                if (stmt.empty()) continue;

                // Leading labels
                while (!stmt.empty()) {
                    std::size_t colon = std::string_view::npos;
                    for (std::size_t i = 0; i < stmt.size(); ++i) {
                        char c = stmt[i];
                        if (c == ':') { colon = i; break; }
                        if (c == ' ' || c == '\t' || c == '"' || c == ',') break;
                    }
                    if (colon == std::string_view::npos || colon == 0) break;

                    std::string_view lbl = trim_ws(stmt.substr(0, colon));
                    stmt = trim_ws(stmt.substr(colon + 1));

                    if (!in_text) {
                        if (!lbl.empty() && !is_all_digits(lbl) && is_valid_asm_symbol(lbl)) {
                            std::string_view ilbl = mod.intern(lbl);
                            mod.data_symbols.push_back(ilbl);
                            AsmDataItem di;
                            di.name = ilbl;
                            di.section = cur_data_sec;
                            di.is_mut = cur_data_mut;
                            di.is_global = globals.contains(ilbl);
                            cur_data_idx = mod.data_items.size();
                            mod.data_items.push_back(std::move(di));
                        }
                        continue;
                    }

                    if (is_all_digits(lbl)) {
                        uint32_t num_id = 0;
                        if (parse_u32_strict(lbl, num_id)) {
                            if (cur_fn_idx == kNone) ensure_fn("_asm_entry", false);
                            AsmLabel al;
                            al.is_numeric = true;
                            al.num_id = num_id;
                            mod.functions[cur_fn_idx].items.push_back(AsmItem{al});
                            ++stats.labels_emitted;
                        }
                    } else if (lbl.front() == '.' || is_darwin_local(lbl)) {
                        if (cur_fn_idx == kNone) ensure_fn("_asm_entry", false);
                        AsmLabel al;
                        al.name = mod.intern(lbl);
                        mod.functions[cur_fn_idx].items.push_back(AsmItem{al});
                        ++stats.labels_emitted;
                    } else {
                        std::string_view ilbl = mod.intern(lbl);
                        bool start_new = (cur_fn_idx == kNone) || globals.contains(ilbl) || func_syms.contains(ilbl);
                        if (start_new) {
                            ensure_fn(ilbl, globals.contains(ilbl));
                        } else {
                            AsmLabel al;
                            al.name = ilbl;
                            mod.functions[cur_fn_idx].items.push_back(AsmItem{al});
                            ++stats.labels_emitted;
                        }
                    }
                }

                if (stmt.empty()) continue;

                // Directives
                if (stmt.front() == '.') {
                    auto sp = stmt.find_first_of(" \t");
                    char dbuf[64];
                    std::string_view dir = lower_short(
                        sp == std::string_view::npos ? stmt : stmt.substr(0, sp), dbuf);
                    std::string_view arg =
                        (sp == std::string_view::npos) ? std::string_view{} : trim_ws(stmt.substr(sp));

                    if (dir == ".text") {
                        in_text = true;
                        cur_data_idx = kNone;
                    } else if (dir == ".data") {
                        in_text = false;
                        cur_data_sec = ".data";
                        cur_data_mut = true;
                        cur_data_idx = kNone;
                    } else if (dir == ".rodata" || dir == ".const" || dir == ".cstring") {
                        if (dir == ".const" || dir == ".cstring") mod.detected_os = TargetOs::MacOS;
                        in_text = false;
                        cur_data_sec = ".rodata";
                        cur_data_mut = false;
                        cur_data_idx = kNone;
                    } else if (dir == ".bss") {
                        in_text = false;
                        cur_data_sec = ".bss";
                        cur_data_mut = true;
                        cur_data_idx = kNone;
                    } else if (dir == ".section") {
                        std::string arg_lo = to_lower_ascii(arg);
                        if (arg_lo.find("__text") != std::string::npos ||
                            arg_lo.find("__data") != std::string::npos ||
                            arg_lo.find("__const") != std::string::npos) {
                            mod.detected_os = TargetOs::MacOS;
                        }
                        if (arg_lo.find(".text") != std::string::npos ||
                            arg_lo.find("__text,__text") != std::string::npos) {
                            in_text = true;
                            cur_data_idx = kNone;
                        } else {
                            in_text = false;
                            cur_data_idx = kNone;
                            if (arg_lo.find(".bss") != std::string::npos ||
                                arg_lo.find("__bss") != std::string::npos) {
                                cur_data_sec = ".bss";
                                cur_data_mut = true;
                            } else if (arg_lo.find(".rodata") != std::string::npos ||
                                       arg_lo.find(".rdata") != std::string::npos ||
                                       arg_lo.find("__const") != std::string::npos ||
                                       arg_lo.find("__cstring") != std::string::npos ||
                                       arg_lo.find("__literal") != std::string::npos) {
                                cur_data_sec = ".rodata";
                                cur_data_mut = false;
                            } else {
                                cur_data_sec = ".data";
                                cur_data_mut = true;
                            }
                        }
                    } else if (dir == ".subsections_via_symbols" || dir == ".build_version" ||
                               dir == ".alt_entry" || dir == ".no_dead_strip") {
                        mod.detected_os = TargetOs::MacOS;
                    } else if (dir == ".def" || dir == ".seh_proc" || dir == ".seh_endproc" ||
                               dir == ".seh_save_fplr_x" || dir == ".seh_endprologue") {
                        mod.detected_os = TargetOs::Windows;
                        if (dir == ".def" && !arg.empty()) {
                            auto dsp = arg.find_first_of(" \t,;");
                            std::string_view dsym = (dsp == std::string_view::npos) ? arg : arg.substr(0, dsp);
                            if (is_valid_asm_symbol(dsym)) func_syms.insert(mod.intern(dsym));
                        }
                    } else if (dir == ".globl" || dir == ".global" || dir == ".private_extern") {
                        if (dir == ".private_extern") mod.detected_os = TargetOs::MacOS;
                        split_ops(arg, raw_ops);
                        for (auto sym : raw_ops) {
                            sym = trim_ws(sym);
                            if (!sym.empty()) {
                                std::string_view isym = mod.intern(sym);
                                globals.insert(isym);
                                for (auto& f : mod.functions) {
                                    if (f.name == isym) f.is_global = true;
                                }
                                for (auto& d_item : mod.data_items) {
                                    if (d_item.name == isym) d_item.is_global = true;
                                }
                            }
                        }
                    } else if (dir == ".type") {
                        split_ops(arg, raw_ops);
                        if (raw_ops.size() >= 2 &&
                            to_lower_ascii(raw_ops[1]).find("function") != std::string::npos) {
                            func_syms.insert(mod.intern(raw_ops[0]));
                        }
                    } else if (!in_text || dir == ".comm" || dir == ".lcomm" || dir == ".zerofill") {
                        if (handle_gas_data_directive(dir, arg, cur_data_idx, mod, pp.consts)) {
                            continue;
                        }
                    }
                    ++stats.directives_skipped;
                    continue;
                }

                if (!in_text) continue;
                if (cur_fn_idx == kNone) ensure_fn("_asm_entry", false);
                auto& cur_fn = mod.functions[cur_fn_idx];

                auto sp = stmt.find_first_of(" \t");
                std::string_view raw_mn = (sp == std::string_view::npos) ? stmt : stmt.substr(0, sp);
                std::string_view rest = (sp == std::string_view::npos) ? std::string_view{} : trim_ws(stmt.substr(sp));

                AsmInst inst;
                if (keep_raw) inst.raw_line = mod.intern(stmt);
                inst.mnemonic = normalize_arm_mnemonic(raw_mn, inst.normalized, mod);

                char rbuf[64];
                if (inst.mnemonic == "dmb" && lower_short(rest, rbuf) == "ish") {
                    inst.mnemonic = "dmb_ish";
                    inst.normalized = true;
                    cur_fn.items.push_back(AsmItem{inst});
                    continue;
                }
                if (inst.mnemonic == "dsb" && lower_short(rest, rbuf) == "sy") {
                    inst.mnemonic = "dsb_sy";
                    inst.normalized = true;
                    cur_fn.items.push_back(AsmItem{inst});
                    continue;
                }

                raw_ops.clear();
                if (!rest.empty()) split_ops(rest, raw_ops);
                bool branch = is_arm_branch(inst.mnemonic);
                bool ok = true;
                std::string_view err;

                for (std::size_t oi = 0; oi < raw_ops.size(); ++oi) {
                    if (inst.ops.size() >= SmallArray<AsmOperand, 4>::kCapacity) {
                        ok = false; err = "too many operands"; break;
                    }
                    std::string_view rop = trim_ws(raw_ops[oi]);
                    if (rop.empty()) { ok = false; err = "empty operand"; break; }

                    if (rop.front() == '[') {
                        auto rb = rop.find(']');
                        if (rb == std::string_view::npos) { ok = false; err = "unclosed '['"; break; }
                        MemOp mem;
                        auto after = trim_ws(rop.substr(rb + 1));
                        if (after == "!") {
                            mem.pre_index = true;
                        } else if (!after.empty()) {
                            ok = false; err = "trailing tokens after ']'"; break;
                        }

                        auto inner = trim_ws(rop.substr(1, rb - 1));
                        split_ops(inner, mem_parts);
                        if (mem_parts.empty() || mem_parts.size() > 2) {
                            ok = false; err = "unsupported memory operand form"; break;
                        }
                        std::string_view breg = lookup_arm_base_reg_canon(mem_parts[0]);
                        if (breg.empty()) {
                            ok = false; err = "unsupported base reg"; break;
                        }
                        mem.base = breg;
                        if (mem_parts.size() == 2) {
                            auto off_s = trim_ws(mem_parts[1]);
                            if (!off_s.empty() && off_s.front() == '#') off_s = trim_ws(off_s.substr(1));
                            int64_t d = 0;
                            if (!parse_int_literal(off_s, d) &&
                                !eval_const_expr(off_s, pp.consts, ExprSyntax::Gas, d)) {
                                ok = false; err = "register/complex offset unsupported"; break;
                            }
                            mem.disp = d;
                        }
                        if (!mem.pre_index && mem_parts.size() == 1 && oi + 1 < raw_ops.size()) {
                            auto next_op = trim_ws(raw_ops[oi + 1]);
                            if (!next_op.empty()) {
                                int64_t pd = 0;
                                auto ps = (next_op.front() == '#') ? trim_ws(next_op.substr(1)) : next_op;
                                if (parse_int_literal(ps, pd) ||
                                    eval_const_expr(ps, pp.consts, ExprSyntax::Gas, pd)) {
                                    mem.post_index = true;
                                    mem.post_imm = pd;
                                    mem.disp = pd;
                                    ++oi;
                                }
                            }
                        }
                        inst.ops.push_back(mem);
                        continue;
                    }

                    {
                        auto ssp = rop.find_first_of(" \t");
                        if (ssp != std::string_view::npos) {
                            char sbuf[64];
                            std::string_view sk = lower_short(rop.substr(0, ssp), sbuf);
                            if (sk == "lsl" || sk == "lsr" || sk == "asr") {
                                auto amt_s = trim_ws(rop.substr(ssp));
                                if (!amt_s.empty() && amt_s.front() == '#') amt_s = trim_ws(amt_s.substr(1));
                                int64_t amt = 0;
                                if (!parse_int_literal(amt_s, amt) &&
                                    !eval_const_expr(amt_s, pp.consts, ExprSyntax::Gas, amt)) {
                                    ok = false; err = "invalid shift amount"; break;
                                }
                                std::string_view sk_lit = (sk == "lsl") ? "lsl" : (sk == "lsr" ? "lsr" : "asr");
                                inst.ops.push_back(ShiftOp{sk_lit, amt});
                                continue;
                            }
                        }
                    }

                    // Handle `#` immediates, including `#:lo12:sym` and `#sym@PAGEOFF`
                    if (rop.front() == '#') {
                        auto im_s = trim_ws(rop.substr(1));
                        if (im_s.starts_with(":lo12:")) {
                            auto sym = trim_ws(im_s.substr(6));
                            if (!is_valid_asm_symbol(sym)) {
                                ok = false; err = "invalid :lo12: symbol"; break;
                            }
                            inst.ops.push_back(ImmOp{0, mod.intern(sym), false});
                            continue;
                        }
                        if (auto at = im_s.find('@'); at != std::string_view::npos) {
                            std::string_view sym = trim_ws(im_s.substr(0, at));
                            std::string_view mod_s = trim_ws(im_s.substr(at + 1));
                            char mbuf[64];
                            if (lower_short(mod_s, mbuf) == "pageoff" && is_valid_asm_symbol(sym)) {
                                mod.detected_os = TargetOs::MacOS;
                                inst.ops.push_back(ImmOp{0, mod.intern(sym), false});
                                continue;
                            }
                        }
                        int64_t iv = 0;
                        if (parse_int_literal(im_s, iv) ||
                            eval_const_expr(im_s, pp.consts, ExprSyntax::Gas, iv)) {
                            inst.ops.push_back(ImmOp{iv, {}, true});
                            continue;
                        }
                        ok = false; err = "unsupported immediate expression"; break;
                    }
                    // Apple Darwin `@PAGE` / `@PAGEOFF` / `@GOTPAGE` relocations
                    if (auto at = rop.find('@'); at != std::string_view::npos) {
                        std::string_view sym = trim_ws(rop.substr(0, at));
                        std::string_view mod_s = trim_ws(rop.substr(at + 1));
                        char mbuf[64];
                        std::string_view mod_lo = lower_short(mod_s, mbuf);
                        if (mod_lo == "page" && is_valid_asm_symbol(sym)) {
                            mod.detected_os = TargetOs::MacOS;
                            LabelOp lop;
                            lop.name = mod.intern(sym);
                            lop.is_local = (sym.front() == '.');
                            inst.ops.push_back(lop);
                            continue;
                        }
                        if (mod_lo == "pageoff" && is_valid_asm_symbol(sym)) {
                            mod.detected_os = TargetOs::MacOS;
                            inst.ops.push_back(ImmOp{0, mod.intern(sym), false});
                            continue;
                        }
                        ok = false; err = "unsupported AArch64 relocation modifier"; break;
                    }
                    if (rop.starts_with(":lo12:")) {
                        auto sym = trim_ws(rop.substr(6));
                        if (!is_valid_asm_symbol(sym)) {
                            ok = false; err = "invalid :lo12: symbol"; break;
                        }
                        inst.ops.push_back(ImmOp{0, mod.intern(sym), false});
                        continue;
                    }
                    if (rop.starts_with(":pg_hi21:")) {
                        auto sym = trim_ws(rop.substr(9));
                        if (!is_valid_asm_symbol(sym)) {
                            ok = false; err = "invalid :pg_hi21: symbol"; break;
                        }
                        LabelOp lop;
                        lop.name = mod.intern(sym);
                        lop.is_local = (sym.front() == '.');
                        inst.ops.push_back(lop);
                        continue;
                    }

                    std::string_view rname = lookup_arm_reg_canon(rop);
                    if (!rname.empty()) {
                        inst.ops.push_back(RegOp{rname});
                        continue;
                    }

                    if (branch || inst.mnemonic == "adrp" || inst.mnemonic == "adr") {
                        uint32_t num = 0;
                        bool is_fwd = false;
                        if (is_numeric_label_ref(rop, num, is_fwd)) {
                            LabelOp lop;
                            lop.is_local = true;
                            lop.is_num_fwd = is_fwd;
                            lop.is_num_bwd = !is_fwd;
                            lop.num_label = num;
                            inst.ops.push_back(lop);
                            continue;
                        }
                        if (!is_valid_asm_symbol(rop)) {
                            ok = false;
                            err = "invalid branch/symbol target";
                            break;
                        }
                        LabelOp lop;
                        lop.name = mod.intern(rop);
                        lop.is_local = (rop.front() == '.');
                        inst.ops.push_back(lop);
                        continue;
                    }

                    int64_t iv = 0;
                    if (parse_int_literal(rop, iv) ||
                        eval_const_expr(rop, pp.consts, ExprSyntax::Gas, iv)) {
                        inst.ops.push_back(ImmOp{iv, {}, true});
                        continue;
                    }

                    ok = false;
                    err = "unsupported operand";
                    break;
                }

                if (ok && inst.mnemonic == "ret" && inst.ops.size() == 1) {
                    if (auto* r = std::get_if<RegOp>(&inst.ops[0]); r && r->name == "x30") {
                        inst.ops.clear();
                        inst.normalized = true;
                    }
                }

                if (!ok) {
                    inst.supported = false;
                    inst.skip_reason = err;
                }

                cur_fn.items.push_back(AsmItem{inst});
            }
        }
        (void)warnings;
    }
};

}  // namespace

std::unique_ptr<DialectParser> make_gas_aarch64_parser() {
    return std::make_unique<GasAArch64Parser>();
}

}  // namespace aw::asm2aw
