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

// Strip `|...|` bar-quoting used by MSVC armasm64 for symbols/sections.
std::string_view strip_bars(std::string_view s) noexcept {
    s = trim_ws(s);
    if (s.size() >= 2 && s.front() == '|' && s.back() == '|') {
        return s.substr(1, s.size() - 2);
    }
    return s;
}

std::string_view strip_armasm_comment(std::string_view line) noexcept {
    char quote = 0;
    for (std::size_t i = 0; i < line.size(); ++i) {
        char c = line[i];
        if (quote != 0) {
            if (c == quote) quote = 0;
            continue;
        }
        if (c == '"' || c == '\'') quote = c;
        else if (c == ';') return line.substr(0, i);
    }
    return line;
}

void split_armasm_csv(std::string_view s, std::vector<std::string_view>& out) {
    out.clear();
    int bracket = 0;
    int paren = 0;
    char quote = 0;
    std::size_t start = 0;
    for (std::size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (quote != 0) {
            if (c == quote) quote = 0;
            continue;
        }
        if (c == '"' || c == '\'') quote = c;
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

// Parse armasm64 numeric label refs: `%F0`, `%B0`, `%FT0`, `%BT0`, `%FA0`, `%BA0`, or `0f`/`0b`
bool parse_armasm_num_ref(std::string_view s, uint32_t& num, bool& is_fwd) noexcept {
    if (s.size() >= 3 && s[0] == '%') {
        std::size_t idx = 1;
        char dir = s[idx];
        if (dir != 'f' && dir != 'F' && dir != 'b' && dir != 'B') return false;
        is_fwd = (dir == 'f' || dir == 'F');
        ++idx;
        // Optional `T` (this routine) or `A` (all routines)
        if (idx < s.size() && (s[idx] == 't' || s[idx] == 'T' || s[idx] == 'a' || s[idx] == 'A')) {
            ++idx;
        }
        return parse_u32_strict(s.substr(idx), num);
    }
    if (s.size() >= 2) {
        char tail = s.back();
        if (tail == 'f' || tail == 'F' || tail == 'b' || tail == 'B') {
            is_fwd = (tail == 'f' || tail == 'F');
            return parse_u32_strict(s.substr(0, s.size() - 1), num);
        }
    }
    return false;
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
        for (const auto& kv : kCondAliases) {
            if (m == kv.first) {
                normalized = true;
                return kv.second;
            }
        }
    }
    if (m == "b.hs") { normalized = true; return "b.cs"; }
    if (m == "b.lo") { normalized = true; return "b.cc"; }

    if (auto descs = gen::aarch64::lookup_mnemonic(m); !descs.empty()) {
        return descs[0].mnemonic;
    }
    return mod.intern(m);
}

bool parse_armasm_operand(std::string_view raw, bool is_branch_target, bool is_adrp_target,
                          const StringMap<int64_t>& consts, AsmModule& mod,
                          AsmOperand& out, std::string_view& err) {
    std::string_view s = trim_ws(raw);
    if (s.empty()) {
        err = "empty operand";
        return false;
    }

    // Memory operand `[base]` / `[base, #imm]` / `[base, #imm]!`
    if (s.front() == '[') {
        bool pre_idx = false;
        if (s.size() >= 2 && s.back() == '!') {
            pre_idx = true;
            s.remove_suffix(1);
            s = trim_ws(s);
        }
        if (s.size() < 2 || s.back() != ']') {
            err = "malformed memory operand";
            return false;
        }
        std::string_view inner = trim_ws(s.substr(1, s.size() - 2));
        std::vector<std::string_view> parts;
        split_armasm_csv(inner, parts);
        if (parts.empty() || parts.size() > 2) {
            err = "unsupported memory addressing mode";
            return false;
        }
        std::string_view base = lookup_arm_base_reg_canon(parts[0]);
        if (base.empty()) {
            err = "invalid memory base register";
            return false;
        }
        MemOp m;
        m.base = base;
        m.pre_index = pre_idx;
        if (parts.size() == 2) {
            std::string_view off = trim_ws(parts[1]);
            if (!off.empty() && off.front() == '#') off = trim_ws(off.substr(1));
            int64_t disp = 0;
            if (!parse_int_literal(off, disp) && !eval_const_expr(off, consts, ExprSyntax::ArmAsm, disp)) {
                err = "unsupported non-constant memory offset";
                return false;
            }
            m.disp = disp;
        }
        out = m;
        return true;
    }

    // Shift operand: `lsl #N`
    {
        std::size_t sp = s.find_first_of(" \t");
        if (sp != std::string_view::npos) {
            char buf[64];
            std::string_view kw = lower_short(s.substr(0, sp), buf);
            if (kw == "lsl" || kw == "lsr" || kw == "asr" || kw == "ror" ||
                kw == "uxtw" || kw == "sxtw" || kw == "uxtx" || kw == "sxtx") {
                std::string_view amt_sv = trim_ws(s.substr(sp + 1));
                if (!amt_sv.empty() && amt_sv.front() == '#') amt_sv = trim_ws(amt_sv.substr(1));
                int64_t amt = 0;
                if (!parse_int_literal(amt_sv, amt) &&
                    !eval_const_expr(amt_sv, consts, ExprSyntax::ArmAsm, amt)) {
                    err = "invalid shift amount";
                    return false;
                }
                if (kw != "lsl" || amt < 0 || amt > 63) {
                    err = "unsupported shift modifier";
                    return false;
                }
                out = ShiftOp{"lsl", static_cast<uint8_t>(amt)};
                return true;
            }
        }
    }

    // Immediate: `#imm` or `#:lo12:sym` or `:lo12:sym`
    if (s.front() == '#') {
        std::string_view body = trim_ws(s.substr(1));
        if (body.starts_with(":lo12:") || body.starts_with(":LO12:")) {
            std::string_view sym = strip_bars(body.substr(6));
            if (!is_valid_asm_symbol(sym)) {
                err = "invalid :lo12: symbol";
                return false;
            }
            out = ImmOp{0, mod.intern(sym), true};
            return true;
        }
        int64_t iv = 0;
        if (!parse_int_literal(body, iv) && !eval_const_expr(body, consts, ExprSyntax::ArmAsm, iv)) {
            err = "non-constant immediate";
            return false;
        }
        out = ImmOp{iv, {}, true};
        return true;
    }

    if (s.starts_with(":lo12:") || s.starts_with(":LO12:")) {
        std::string_view sym = strip_bars(s.substr(6));
        if (!is_valid_asm_symbol(sym)) {
            err = "invalid :lo12: symbol";
            return false;
        }
        out = ImmOp{0, mod.intern(sym), true};
        return true;
    }

    // Register
    std::string_view reg_canon = lookup_arm_reg_canon(s);
    if (!reg_canon.empty()) {
        out = RegOp{reg_canon};
        return true;
    }

    // Branch / adrp target
    if (is_branch_target || is_adrp_target) {
        uint32_t num = 0;
        bool is_fwd = false;
        if (is_branch_target && parse_armasm_num_ref(s, num, is_fwd)) {
            LabelOp lop;
            lop.is_local = true;
            lop.is_num_fwd = is_fwd;
            lop.is_num_bwd = !is_fwd;
            lop.num_label = num;
            out = lop;
            return true;
        }
        std::string_view sym = strip_bars(s);
        if (auto at = sym.find('@'); at != std::string_view::npos) sym = sym.substr(0, at);
        if (!is_valid_asm_symbol(sym)) {
            err = "invalid branch/adrp target";
            return false;
        }
        LabelOp lop;
        lop.name = mod.intern(sym);
        lop.is_local = (!sym.empty() && sym.front() == '.');
        out = lop;
        return true;
    }

    // Bare immediate constant (armasm64 allows omitting `#` on constants)
    int64_t iv = 0;
    if (parse_int_literal(s, iv) || eval_const_expr(s, consts, ExprSyntax::ArmAsm, iv)) {
        out = ImmOp{iv, {}, true};
        return true;
    }

    // Bare data symbol for `add x0, x0, sym` (:lo12: implicit)
    std::string_view sym = strip_bars(s);
    if (is_valid_asm_symbol(sym)) {
        out = ImmOp{0, mod.intern(sym), true};
        return true;
    }

    err = "unsupported operand";
    return false;
}

std::size_t armasm_data_elem_size(std::string_view lo) noexcept {
    if (lo == "dcb") return 1;
    if (lo == "dcw" || lo == "dcwu") return 2;
    if (lo == "dcd" || lo == "dcdu" || lo == "dcfs" || lo == "dcfsu") return 4;
    if (lo == "dcq" || lo == "dcqu" || lo == "dcfd" || lo == "dcfdu") return 8;
    return 0;
}

bool handle_armasm_data(std::string_view kw_lo, std::string_view arg, std::size_t cur_data_idx,
                        AsmModule& mod, const StringMap<int64_t>& consts) {
    if (cur_data_idx >= mod.data_items.size()) return false;
    auto& di = mod.data_items[cur_data_idx];

    if (kw_lo == "space" || kw_lo == "%") {
        int64_t cnt = 0;
        if (eval_const_expr(arg, consts, ExprSyntax::ArmAsm, cnt) && cnt > 0) {
            append_data_zeros(di, static_cast<uint64_t>(cnt));
        }
        return true;
    }

    if (kw_lo == "fill") {
        std::vector<std::string_view> parts;
        split_armasm_csv(arg, parts);
        if (!parts.empty()) {
            int64_t cnt = 0, val = 0, sz = 1;
            if (eval_const_expr(parts[0], consts, ExprSyntax::ArmAsm, cnt) && cnt > 0) {
                if (parts.size() >= 2) (void)eval_const_expr(parts[1], consts, ExprSyntax::ArmAsm, val);
                if (parts.size() >= 3) (void)eval_const_expr(parts[2], consts, ExprSyntax::ArmAsm, sz);
                if (sz > 0 && sz <= 8) {
                    uint64_t ucnt = static_cast<uint64_t>(cnt);
                    uint64_t usz = static_cast<uint64_t>(sz);
                    uint64_t total = (ucnt > kMaxDataTotalBytes / usz) ? kMaxDataTotalBytes : (ucnt * usz);
                    if (val == 0) {
                        append_data_zeros(di, total);
                    } else if (flush_data_zeros(di) &&
                               ucnt <= (kMaxDataLiteralBytes - di.bytes.size()) / usz) {
                        for (uint64_t k = 0; k < ucnt; ++k) {
                            append_le_uint(di.bytes, static_cast<uint64_t>(val), static_cast<std::size_t>(usz));
                        }
                    } else {
                        di.truncated = true;
                        append_data_zeros(di, total);
                    }
                }
            }
        }
        return true;
    }

    std::size_t elem_sz = armasm_data_elem_size(kw_lo);
    if (elem_sz == 0) return false;

    std::vector<std::string_view> items;
    split_armasm_csv(arg, items);
    std::vector<uint8_t> tmp;
    for (std::string_view tok : items) {
        if (tok.empty()) continue;
        if (tok.size() >= 2 &&
            ((tok.front() == '"' && tok.back() == '"') ||
             (tok.front() == '\'' && tok.back() == '\''))) {
            tmp.clear();
            for (std::size_t i = 1; i + 1 < tok.size(); ++i) {
                tmp.push_back(static_cast<uint8_t>(tok[i]));
            }
            if (elem_sz > 1 && (tmp.size() % elem_sz) != 0) {
                tmp.resize(tmp.size() + (elem_sz - (tmp.size() % elem_sz)), 0u);
            }
            append_data_bytes(di, tmp);
            continue;
        }
        int64_t v = 0;
        (void)eval_const_expr(tok, consts, ExprSyntax::ArmAsm, v);
        append_data_le_uint(di, static_cast<uint64_t>(v), elem_sz);
    }
    return true;
}

bool is_armasm_data_kw(std::string_view lo) noexcept {
    return armasm_data_elem_size(lo) > 0 || lo == "space" || lo == "%" || lo == "fill";
}

class ArmAsm64Parser final : public DialectParser {
public:
    void parse(std::string_view raw_src, AsmModule& mod, const TranslateOptions& opts,
               TranslateStats& stats, std::vector<std::string>& /*warnings*/) override {
        mod.arch = Arch::AArch64;
        mod.detected_dialect = Dialect::ArmAsm64;
        mod.detected_os = TargetOs::Windows;

        auto pp = preprocess_source(raw_src, Dialect::ArmAsm64, opts);
        std::string_view src = pp.text;

        constexpr std::size_t kNone = ~std::size_t{0};
        std::unordered_set<std::string_view> globals;
        bool in_text = true;
        bool in_proc = false;
        std::string_view cur_data_sec = ".rodata";
        bool cur_data_mut = false;
        std::size_t cur_fn_idx = kNone;
        std::size_t cur_data_idx = kNone;
        const bool keep_raw = opts.preserve_comments || opts.strict;

        std::vector<std::string_view> raw_ops;
        raw_ops.reserve(4);

        auto start_fn = [&](std::string_view name) {
            std::string_view clean = strip_bars(name);
            std::string_view interned = mod.intern(clean);
            AsmFunc fn;
            fn.name = interned;
            fn.is_global = globals.contains(interned);
            cur_fn_idx = mod.functions.size();
            mod.functions.push_back(std::move(fn));
        };

        auto start_data = [&](std::string_view name) {
            std::string_view clean = strip_bars(name);
            std::string_view ilbl = mod.intern(clean);
            mod.data_symbols.push_back(ilbl);
            AsmDataItem di;
            di.name = ilbl;
            di.section = cur_data_sec;
            di.is_mut = cur_data_mut;
            di.is_global = globals.contains(ilbl);
            cur_data_idx = mod.data_items.size();
            mod.data_items.push_back(std::move(di));
        };

        auto is_directive_kw = [](std::string_view lo) noexcept {
            return lo == "area" || lo == "export" || lo == "global" || lo == "import" ||
                   lo == "extern" || lo == "end" || lo == "endp" || lo == "leaf_entry" ||
                   lo == "leaf_end" || lo == "nested_entry" || lo == "nested_end" ||
                   lo == "prolog_end" || lo == "epilog_start" || lo == "epilog_end" ||
                   lo == "epilog_return" || lo == "alternate_entry" || lo == "align" ||
                   lo == "ltorg" || lo == "rout" || lo == "ttl" || lo == "subt" ||
                   lo == "opt" || lo == "preserve8" || lo == "require8" || lo == "keep" ||
                   lo == "nofp" || lo == "include" || lo == "get" || lo == "thumb" || lo == "arm";
        };

        std::size_t pos = 0;
        while (pos < src.size()) {
            std::size_t nl = src.find('\n', pos);
            std::string_view raw_line =
                (nl == std::string_view::npos) ? src.substr(pos) : src.substr(pos, nl - pos);
            pos = (nl == std::string_view::npos) ? src.size() : nl + 1;
            ++stats.lines_read;

            if (!raw_line.empty() && raw_line.back() == '\r') raw_line.remove_suffix(1);
            std::string_view no_cmt = strip_armasm_comment(raw_line);
            bool col0 = !no_cmt.empty() && no_cmt.front() != ' ' && no_cmt.front() != '\t';
            std::string_view stmt = trim_ws(no_cmt);
            if (stmt.empty()) continue;

            // Check leading token
            std::size_t sp1 = stmt.find_first_of(" \t");
            std::string_view tok1 = (sp1 == std::string_view::npos) ? stmt : stmt.substr(0, sp1);
            std::string_view rest1 = (sp1 == std::string_view::npos) ? std::string_view{} : trim_ws(stmt.substr(sp1 + 1));

            // Strip optional trailing `:` on labels
            bool had_colon = false;
            if (tok1.size() >= 2 && tok1.back() == ':') {
                had_colon = true;
                tok1.remove_suffix(1);
            }

            char b1[64];
            std::string_view lo1 = lower_short(tok1, b1);

            // Peek second token for `name PROC` / `name ENDP` / `name DATA_DIR` (even when indented)
            std::size_t sp2_peek = rest1.find_first_of(" \t");
            std::string_view tok2_peek = (sp2_peek == std::string_view::npos) ? rest1 : rest1.substr(0, sp2_peek);
            std::string_view rest2_peek = (sp2_peek == std::string_view::npos) ? std::string_view{} : trim_ws(rest1.substr(sp2_peek + 1));
            char b2_peek[64];
            std::string_view lo2_peek = lower_short(tok2_peek, b2_peek);

            if (!is_directive_kw(lo1) && !is_armasm_data_kw(lo1)) {
                if (lo2_peek == "proc" || lo2_peek == "function") {
                    ++stats.directives_skipped;
                    std::string_view clean = strip_bars(tok1);
                    if (!clean.empty()) {
                        in_text = true;
                        in_proc = true;
                        start_fn(clean);
                    }
                    continue;
                }
                if (lo2_peek == "endp" || lo2_peek == "endfunc") {
                    ++stats.directives_skipped;
                    in_proc = false;
                    cur_fn_idx = kNone;
                    continue;
                }
                if (!in_text && is_armasm_data_kw(lo2_peek)) {
                    std::string_view clean = strip_bars(tok1);
                    if (!clean.empty()) {
                        start_data(clean);
                        (void)handle_armasm_data(lo2_peek, rest2_peek, cur_data_idx, mod, pp.consts);
                    }
                    continue;
                }
            }

            // Handle column-0 label (or colon-terminated label) unless tok1 is a known standalone directive
            // or a known column-0 AArch64 instruction (e.g. `ret` without indentation)
            bool is_known_mn = !had_colon && !lo1.empty() && !gen::aarch64::lookup_mnemonic(lo1).empty();
            if ((col0 || had_colon) && !is_directive_kw(lo1) && !is_armasm_data_kw(lo1) && !is_known_mn) {
                // Standalone label (possibly followed on the same line by an instruction)
                std::string_view clean_lbl = strip_bars(tok1);
                if (clean_lbl.empty()) {
                    if (rest1.empty()) continue;
                } else if (!in_text) {
                    if (is_valid_asm_symbol(clean_lbl)) start_data(clean_lbl);
                } else if (is_all_digits(clean_lbl)) {
                    uint32_t nid = 0;
                    if (parse_u32_strict(clean_lbl, nid)) {
                        if (cur_fn_idx == kNone) start_fn("asm_entry");
                        AsmLabel al;
                        al.is_numeric = true;
                        al.num_id = nid;
                        mod.functions[cur_fn_idx].items.push_back(AsmItem{al});
                        ++stats.labels_emitted;
                    }
                } else if (in_proc || clean_lbl.front() == '.') {
                    if (cur_fn_idx == kNone) start_fn("asm_entry");
                    AsmLabel al;
                    al.name = mod.intern(clean_lbl);
                    mod.functions[cur_fn_idx].items.push_back(AsmItem{al});
                    ++stats.labels_emitted;
                } else {
                    start_fn(clean_lbl);
                }

                if (rest1.empty()) continue;
                stmt = rest1;
                sp1 = stmt.find_first_of(" \t");
                tok1 = (sp1 == std::string_view::npos) ? stmt : stmt.substr(0, sp1);
                rest1 = (sp1 == std::string_view::npos) ? std::string_view{} : trim_ws(stmt.substr(sp1 + 1));
                lo1 = lower_short(tok1, b1);
            }

            if (lo1 == "end") {
                ++stats.directives_skipped;
                break;
            }

            if (lo1 == "area") {
                ++stats.directives_skipped;
                std::vector<std::string_view> ap;
                split_armasm_csv(rest1, ap);
                bool has_code_attr = false;
                bool has_noinit = false;
                bool has_readonly = false;
                std::string sec_name_lo = ap.empty() ? std::string{} : to_lower_ascii(strip_bars(ap[0]));
                for (std::size_t ai = 1; ai < ap.size(); ++ai) {
                    std::string alo = to_lower_ascii(trim_ws(ap[ai]));
                    if (alo == "code") has_code_attr = true;
                    else if (alo == "noinit") has_noinit = true;
                    else if (alo == "readonly") has_readonly = true;
                }
                if (has_code_attr || sec_name_lo == ".text") {
                    in_text = true;
                    cur_data_idx = kNone;
                } else {
                    in_text = false;
                    in_proc = false;
                    cur_fn_idx = kNone;
                    cur_data_idx = kNone;
                    if (has_noinit || sec_name_lo.find(".bss") != std::string::npos) {
                        cur_data_sec = ".bss";
                        cur_data_mut = true;
                    } else if (has_readonly ||
                               sec_name_lo.find(".rdata") != std::string::npos ||
                               sec_name_lo.find(".rodata") != std::string::npos) {
                        cur_data_sec = ".rodata";
                        cur_data_mut = false;
                    } else {
                        cur_data_sec = ".data";
                        cur_data_mut = true;
                    }
                }
                continue;
            }

            if (lo1 == "export" || lo1 == "global") {
                ++stats.directives_skipped;
                std::vector<std::string_view> syms;
                split_armasm_csv(rest1, syms);
                if (!syms.empty()) {
                    // `EXPORT sym [, [WEAK]]` -> first CSV item is the symbol
                    std::string_view s = strip_bars(syms[0]);
                    if (auto br = s.find('['); br != std::string_view::npos) s = trim_ws(s.substr(0, br));
                    if (!s.empty()) {
                        std::string_view is = mod.intern(s);
                        globals.insert(is);
                        for (auto& fn : mod.functions) {
                            if (fn.name == is) fn.is_global = true;
                        }
                        for (auto& di : mod.data_items) {
                            if (di.name == is) di.is_global = true;
                        }
                    }
                }
                continue;
            }

            if (lo1 == "leaf_entry" || lo1 == "nested_entry") {
                ++stats.directives_skipped;
                std::vector<std::string_view> parts;
                split_armasm_csv(rest1, parts);
                if (!parts.empty()) {
                    std::string_view fname = strip_bars(parts[0]);
                    if (!fname.empty()) {
                        in_text = true;
                        in_proc = true;
                        std::string_view is = mod.intern(fname);
                        globals.insert(is);
                        start_fn(fname);
                    }
                }
                continue;
            }

            if (lo1 == "leaf_end" || lo1 == "nested_end" || lo1 == "endp" || lo1 == "endfunc") {
                ++stats.directives_skipped;
                in_proc = false;
                cur_fn_idx = kNone;
                continue;
            }

            if (lo1 == "epilog_return") {
                if (cur_fn_idx == kNone) start_fn("asm_entry");
                AsmInst ri;
                ri.mnemonic = "ret";
                ri.normalized = true;
                mod.functions[cur_fn_idx].items.push_back(AsmItem{ri});
                continue;
            }

            if (is_directive_kw(lo1)) {
                ++stats.directives_skipped;
                continue;
            }

            if (!in_text) {
                if (is_armasm_data_kw(lo1)) {
                    (void)handle_armasm_data(lo1, rest1, cur_data_idx, mod, pp.consts);
                }
                continue;
            }

            if (cur_fn_idx == kNone) start_fn("asm_entry");

            AsmInst inst;
            if (keep_raw) inst.raw_line = mod.intern(stmt);
            bool norm = false;
            inst.mnemonic = normalize_arm_mnemonic(tok1, norm, mod);
            inst.normalized = norm;

            // Normalize AArch64 barriers (`dmb ish` -> `dmb_ish`, `dsb sy` -> `dsb_sy`)
            if ((inst.mnemonic == "dmb" || inst.mnemonic == "dsb") && !rest1.empty()) {
                char bbuf[64];
                std::string_view bar = lower_short(rest1, bbuf);
                if (inst.mnemonic == "dmb" && bar == "ish") {
                    inst.mnemonic = "dmb_ish";
                    inst.normalized = true;
                    mod.functions[cur_fn_idx].items.push_back(AsmItem{inst});
                    continue;
                }
                if (inst.mnemonic == "dsb" && bar == "sy") {
                    inst.mnemonic = "dsb_sy";
                    inst.normalized = true;
                    mod.functions[cur_fn_idx].items.push_back(AsmItem{inst});
                    continue;
                }
            }

            bool is_br = is_arm_branch(inst.mnemonic);
            bool is_adrp = (inst.mnemonic == "adrp" || inst.mnemonic == "adr");

            if (!rest1.empty()) {
                split_armasm_csv(rest1, raw_ops);
                for (std::size_t oi = 0; oi < raw_ops.size(); ++oi) {
                    // Post-indexed `[base], #imm` comes in as two consecutive comma-separated operands
                    if (oi > 0 && !inst.ops.empty()) {
                        if (auto* prev_mem = std::get_if<MemOp>(&inst.ops[inst.ops.size() - 1])) {
                            if (!prev_mem->pre_index && !prev_mem->post_index && prev_mem->disp == 0) {
                                std::string_view off = trim_ws(raw_ops[oi]);
                                if (!off.empty() && off.front() == '#') off = trim_ws(off.substr(1));
                                int64_t post_val = 0;
                                if (parse_int_literal(off, post_val) ||
                                    eval_const_expr(off, pp.consts, ExprSyntax::ArmAsm, post_val)) {
                                    prev_mem->post_index = true;
                                    prev_mem->post_imm = post_val;
                                    prev_mem->disp = post_val;
                                    continue;
                                }
                            }
                        }
                    }

                    if (inst.ops.size() >= 4) {
                        inst.supported = false;
                        inst.skip_reason = "too many operands";
                        break;
                    }

                    bool br_op = is_br && (oi == raw_ops.size() - 1);
                    bool adrp_op = is_adrp && (oi == 1);
                    AsmOperand op;
                    std::string_view err;
                    if (!parse_armasm_operand(raw_ops[oi], br_op, adrp_op, pp.consts, mod, op, err)) {
                        inst.supported = false;
                        inst.skip_reason = err;
                        break;
                    }
                    inst.ops.push_back(op);
                }
            }

            mod.functions[cur_fn_idx].items.push_back(AsmItem{inst});
        }
    }
};

}  // namespace

std::unique_ptr<DialectParser> make_armasm64_parser() {
    return std::make_unique<ArmAsm64Parser>();
}

}  // namespace aw::asm2aw
