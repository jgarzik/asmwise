#include "asm2aw/preprocess.hpp"
#include "asm2aw/translator.hpp"

#include "x86_64_isa.hpp"
#include "x86_64_regs.hpp"

#include <algorithm>
#include <cstring>
#include <unordered_set>

namespace aw::asm2aw {

namespace {

constexpr uint32_t kMasmAnonLabelId = 0xFFFFFFFEu;

inline std::string_view lower_short(std::string_view s, char (&buf)[64]) noexcept {
    if (s.size() > 64) return {};
    for (std::size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        buf[i] = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
    }
    return std::string_view{buf, s.size()};
}

// Strip `;` MASM line comments while preserving single/double quoted strings.
std::string_view strip_masm_comment(std::string_view line) noexcept {
    char quote = 0;
    for (std::size_t i = 0; i < line.size(); ++i) {
        char c = line[i];
        if (quote != 0) {
            if (c == quote) quote = 0;
            continue;
        }
        if (c == '\'' || c == '"') {
            quote = c;
        } else if (c == ';') {
            return line.substr(0, i);
        }
    }
    return line;
}

void split_masm_csv(std::string_view s, std::vector<std::string_view>& out) {
    out.clear();
    int paren = 0;
    int bracket = 0;
    char quote = 0;
    std::size_t start = 0;
    for (std::size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (quote != 0) {
            if (c == quote) quote = 0;
            continue;
        }
        if (c == '\'' || c == '"') quote = c;
        else if (c == '(') ++paren;
        else if (c == ')') { if (paren > 0) --paren; }
        else if (c == '[') ++bracket;
        else if (c == ']') { if (bracket > 0) --bracket; }
        else if (c == ',' && paren == 0 && bracket == 0) {
            out.push_back(trim_ws(s.substr(start, i - start)));
            start = i + 1;
        }
    }
    auto tail = trim_ws(s.substr(start));
    if (!tail.empty()) out.push_back(tail);
}

std::string_view lookup_x86_reg_canon(std::string_view raw) noexcept {
    char buf[64];
    std::string_view lo = lower_short(raw, buf);
    if (lo.empty()) return {};
    auto r = gen::x86_64::parse_reg(lo);
    if (!r.has_value()) return {};
    return gen::x86_64::reg_info(*r).name;
}

std::string_view lookup_x86_gpr64_canon(std::string_view lo) noexcept {
    if (lo.empty()) return {};
    auto r = gen::x86_64::parse_reg(lo);
    if (!r.has_value()) return {};
    const auto& info = gen::x86_64::reg_info(*r);
    if (info.bank == gen::x86_64::RegBank::Gpr && info.bits == 64) return info.name;
    return {};
}

bool consume_kw_prefix(std::string_view& s, std::string_view kw) noexcept {
    if (s.size() <= kw.size()) return false;
    for (std::size_t i = 0; i < kw.size(); ++i) {
        char c = s[i];
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (c != kw[i]) return false;
    }
    char sep = s[kw.size()];
    if (sep != ' ' && sep != '\t') return false;
    s = trim_ws(s.substr(kw.size() + 1));
    return true;
}

bool parse_masm_size_ptr(std::string_view& rest, MemWidth& width_out) noexcept {
    MemWidth w = MemWidth::None;
    bool matched = false;
    if (consume_kw_prefix(rest, "byte")) { w = MemWidth::Byte; matched = true; }
    else if (consume_kw_prefix(rest, "word")) { w = MemWidth::Word; matched = true; }
    else if (consume_kw_prefix(rest, "dword")) { w = MemWidth::Dword; matched = true; }
    else if (consume_kw_prefix(rest, "qword")) { w = MemWidth::Qword; matched = true; }
    else if (consume_kw_prefix(rest, "oword") || consume_kw_prefix(rest, "xmmword")) {
        w = MemWidth::None;
        matched = true;
    } else if (consume_kw_prefix(rest, "ymmword") || consume_kw_prefix(rest, "zmmword") ||
               consume_kw_prefix(rest, "tbyte") || consume_kw_prefix(rest, "real4") ||
               consume_kw_prefix(rest, "real8") || consume_kw_prefix(rest, "real10")) {
        (void)consume_kw_prefix(rest, "ptr");
        return false;
    }
    if (!matched) return true;
    (void)consume_kw_prefix(rest, "ptr");
    width_out = w;
    return true;
}

bool parse_masm_operand(std::string_view raw, bool is_branch_target,
                        const StringMap<int64_t>& consts, AsmModule& mod,
                        AsmOperand& out, std::string_view& err) {
    std::string_view rest = trim_ws(raw);
    if (rest.empty()) {
        err = "empty operand";
        return false;
    }

    // Branch qualifiers (`SHORT`, `NEAR`, `NEAR PTR`, `FAR`)
    if (is_branch_target) {
        while (consume_kw_prefix(rest, "short") || consume_kw_prefix(rest, "near") ||
               consume_kw_prefix(rest, "ptr")) {
        }
        if (consume_kw_prefix(rest, "far")) {
            err = "far branch unsupported";
            return false;
        }
    }

    // `OFFSET sym` / `IMAGEREL sym`
    if (consume_kw_prefix(rest, "offset")) {
        if (!is_valid_asm_symbol(rest)) {
            err = "invalid OFFSET symbol";
            return false;
        }
        out = ImmOp{0, mod.intern(rest), false};
        return true;
    }

    MemWidth width = MemWidth::None;
    if (!parse_masm_size_ptr(rest, width)) {
        err = "unsupported vector/tbyte operand width";
        return false;
    }

    // Segment override (`fs:[...]` / `gs:[...]`)
    if (rest.find(':') != std::string_view::npos && rest.find('[') != std::string_view::npos) {
        err = "segment override memory operand unsupported";
        return false;
    }

    // Memory operand: `[...]` or `sym[...]` or `disp[...]`
    if (auto lbr = rest.find('['); lbr != std::string_view::npos && rest.back() == ']') {
        std::string_view prefix = trim_ws(rest.substr(0, lbr));
        std::string_view inner = trim_ws(rest.substr(lbr + 1, rest.size() - lbr - 2));
        if (inner.find(':') != std::string_view::npos) {
            err = "segment override inside brackets unsupported";
            return false;
        }

        MemOp mem;
        mem.width = width;
        uint64_t disp_u = 0;

        if (!prefix.empty()) {
            int64_t piv = 0;
            if (parse_int_literal(prefix, piv) || eval_const_expr(prefix, consts, ExprSyntax::Masm, piv)) {
                disp_u += static_cast<uint64_t>(piv);
            } else if (is_valid_asm_symbol(prefix)) {
                mem.symbol = mod.intern(prefix);
            } else {
                err = "unsupported memory prefix before brackets";
                return false;
            }
        }

        // Split inner by top-level `+` and `-` (respecting parentheses)
        std::size_t i = 0;
        int sign = 1;
        while (i < inner.size()) {
            while (i < inner.size() && (inner[i] == ' ' || inner[i] == '\t')) ++i;
            if (i >= inner.size()) break;
            if (inner[i] == '+') { sign = 1; ++i; continue; }
            if (inner[i] == '-') { sign = -1; ++i; continue; }
            std::size_t start = i;
            int paren = 0;
            while (i < inner.size()) {
                char c = inner[i];
                if (c == '(') ++paren;
                else if (c == ')') { if (paren > 0) --paren; }
                else if ((c == '+' || c == '-') && paren == 0) break;
                ++i;
            }
            std::string_view term = trim_ws(inner.substr(start, i - start));
            if (term.empty()) continue;

            int64_t iv = 0;
            if (parse_int_literal(term, iv) || eval_const_expr(term, consts, ExprSyntax::Masm, iv)) {
                uint64_t uiv = static_cast<uint64_t>(iv);
                disp_u = (sign < 0) ? (disp_u - uiv) : (disp_u + uiv);
                sign = 1;
                continue;
            }

            if (auto star = term.find('*'); star != std::string_view::npos) {
                std::string_view lhs = trim_ws(term.substr(0, star));
                std::string_view rhs = trim_ws(term.substr(star + 1));
                char lbuf[64], rbuf[64];
                std::string_view reg_canon = lookup_x86_gpr64_canon(lower_short(lhs, lbuf));
                int64_t sc = 0;
                bool ok_scale = false;
                if (!reg_canon.empty()) {
                    ok_scale = eval_const_expr(rhs, consts, ExprSyntax::Masm, sc);
                } else {
                    reg_canon = lookup_x86_gpr64_canon(lower_short(rhs, rbuf));
                    if (!reg_canon.empty()) {
                        ok_scale = eval_const_expr(lhs, consts, ExprSyntax::Masm, sc);
                    }
                }
                if (reg_canon.empty() || !ok_scale || sign < 0 ||
                    !(sc == 1 || sc == 2 || sc == 4 || sc == 8) || !mem.index.empty()) {
                    err = "unsupported SIB scale expression";
                    return false;
                }
                if (reg_canon == "rsp") {
                    if (sc != 1 || !mem.base.empty()) {
                        err = "rsp cannot be SIB index";
                        return false;
                    }
                    mem.base = "rsp";
                } else {
                    mem.index = reg_canon;
                    mem.scale = static_cast<uint8_t>(sc);
                }
                sign = 1;
                continue;
            }

            char buf[64];
            std::string_view lo = lower_short(term, buf);
            if (lo == "rip") {
                mem.rip_rel = true;
                sign = 1;
                continue;
            }
            std::string_view canon = lookup_x86_gpr64_canon(lo);
            if (!canon.empty()) {
                if (sign < 0) {
                    err = "negative register term unsupported";
                    return false;
                }
                if (mem.base.empty()) {
                    mem.base = canon;
                } else if (mem.index.empty()) {
                    if (canon == "rsp") {
                        if (mem.base == "rsp") {
                            err = "rsp cannot be SIB index";
                            return false;
                        }
                        mem.index = mem.base;
                        mem.base = "rsp";
                        mem.scale = 1;
                    } else {
                        mem.index = canon;
                        mem.scale = 1;
                    }
                } else {
                    err = "too many registers in memory operand";
                    return false;
                }
                sign = 1;
                continue;
            }
            if (!lo.empty() && gen::x86_64::parse_reg(lo).has_value()) {
                err = "non-64-bit address register unsupported";
                return false;
            }

            if (sign < 0 || !mem.symbol.empty() || !is_valid_asm_symbol(term)) {
                err = "unsupported symbolic address expression";
                return false;
            }
            mem.symbol = mod.intern(term);
            sign = 1;
        }

        if (!mem.symbol.empty() && mem.base.empty() && mem.index.empty()) {
            mem.rip_rel = true;
        }
        mem.disp = static_cast<int64_t>(disp_u);
        out = mem;
        return true;
    }

    // Immediate constant expression (handles `0FFh`, `6A09E667H`, `1010b`, `77q`, `'A'`, `CONST`)
    int64_t iv = 0;
    if (parse_int_literal(rest, iv) || eval_const_expr(rest, consts, ExprSyntax::Masm, iv)) {
        out = ImmOp{iv, {}, false};
        return true;
    }

    // Register
    std::string_view reg_canon = lookup_x86_reg_canon(rest);
    if (!reg_canon.empty()) {
        out = RegOp{reg_canon};
        return true;
    }

    // Branch target (including MASM anonymous `@F` / `@B`)
    if (is_branch_target) {
        if (rest.size() == 2 && rest[0] == '@' &&
            (rest[1] == 'f' || rest[1] == 'F' || rest[1] == 'b' || rest[1] == 'B')) {
            LabelOp lop;
            lop.is_local = true;
            lop.is_num_fwd = (rest[1] == 'f' || rest[1] == 'F');
            lop.is_num_bwd = !lop.is_num_fwd;
            lop.num_label = kMasmAnonLabelId;
            out = lop;
            return true;
        }
        if (!is_valid_asm_symbol(rest)) {
            err = "invalid branch target symbol";
            return false;
        }
        LabelOp lop;
        lop.name = mod.intern(rest);
        lop.is_local = (!rest.empty() && rest.front() == '.');
        out = lop;
        return true;
    }

    if (!is_valid_asm_symbol(rest)) {
        err = "unsupported operand";
        return false;
    }
    // In MASM, a bare data symbol in a non-branch operand (e.g. `lea rax, my_table` or `mov eax, my_var`)
    // is a RIP-relative memory reference!
    MemOp mem;
    mem.width = width;
    mem.rip_rel = true;
    mem.symbol = mod.intern(rest);
    out = mem;
    return true;
}

struct MasmNormMn {
    std::string_view mn{};
    bool normalized = false;
};

MasmNormMn normalize_masm_mnemonic(std::string_view raw_mn, bool has_lock, bool has_rep,
                                   AsmModule& mod) {
    char buf[64];
    std::string_view m = lower_short(raw_mn, buf);
    if (m.empty()) return {mod.intern(to_lower_ascii(raw_mn)), false};

    if (has_rep && (m == "ret" || m == "retn")) return {"ret", true};
    if (has_rep && (m == "nop" || m == "pause")) return {"pause", true};
    if (has_lock) {
        if (m == "add") return {"lock_add", true};
        if (m == "sub") return {"lock_sub", true};
        if (m == "cmpxchg") return {"lock_cmpxchg", true};
        if (m == "xadd") return {"lock_xadd", true};
        std::string tmp = "lock_";
        tmp.append(m);
        return {mod.intern(tmp), true};
    }

    if (m == "retn" || m == "retf") return {"ret", true};
    if (m == "movabs") return {"mov", true};
    if (m == "sal") return {"shl", true};
    if (m == "jc") return {"jb", true};
    if (m == "jnc") return {"jae", true};
    if (m == "jnb") return {"jae", true};
    if (m == "jnae") return {"jb", true};
    if (m == "jna") return {"jbe", true};
    if (m == "jnbe") return {"ja", true};
    if (m == "jnge") return {"jl", true};
    if (m == "jnl") return {"jge", true};
    if (m == "jng") return {"jle", true};
    if (m == "jnle") return {"jg", true};
    if (m == "jz") return {"je", true};
    if (m == "jnz") return {"jne", true};
    if (m == "setz") return {"sete", true};
    if (m == "setnz") return {"setne", true};
    if (m == "setc") return {"setb", true};
    if (m == "setnc") return {"setae", true};
    if (m == "cmovz") return {"cmove", true};
    if (m == "cmovnz") return {"cmovne", true};
    if (m == "cmovc") return {"cmovb", true};
    if (m == "cmovnc") return {"cmovae", true};

    if (auto descs = gen::x86_64::lookup_mnemonic(m); !descs.empty()) {
        return {descs[0].mnemonic, false};
    }
    return {mod.intern(m), false};
}

std::size_t masm_data_elem_size(std::string_view lo) noexcept {
    if (lo == "db" || lo == "byte" || lo == "sbyte") return 1;
    if (lo == "dw" || lo == "word" || lo == "sword") return 2;
    if (lo == "dd" || lo == "dword" || lo == "sdword" || lo == "real4") return 4;
    if (lo == "dq" || lo == "qword" || lo == "sqword" || lo == "real8") return 8;
    if (lo == "oword" || lo == "xmmword") return 16;
    return 0;
}

// Recursively append MASM data item(s), including `N DUP (expr_list)` and `?`
void append_masm_data_items(std::string_view arg, std::size_t elem_sz, AsmDataItem& di,
                            const StringMap<int64_t>& consts, int depth = 0) {
    constexpr std::size_t kMaxDataBuf = 4u * 1024u * 1024u;
    if (depth > 8) return;

    auto flush_zeros = [&]() {
        if (di.zero_bytes > 0 && di.bytes.size() + di.zero_bytes <= kMaxDataBuf) {
            di.bytes.insert(di.bytes.end(), static_cast<std::size_t>(di.zero_bytes), 0);
            di.zero_bytes = 0;
        }
    };

    std::vector<std::string_view> items;
    split_masm_csv(arg, items);
    for (std::string_view tok : items) {
        if (tok.empty()) continue;

        // Check for `<count> DUP (<inner>)` (case-insensitive `dup`, optional spaces before `(`)
        std::size_t dup_pos = std::string_view::npos;
        for (std::size_t i = 0; i + 3 < tok.size(); ++i) {
            if (i > 0 && (tok[i - 1] == ' ' || tok[i - 1] == '\t') &&
                (tok[i] == 'd' || tok[i] == 'D') &&
                (tok[i + 1] == 'u' || tok[i + 1] == 'U') &&
                (tok[i + 2] == 'p' || tok[i + 2] == 'P')) {
                std::size_t after = i + 3;
                while (after < tok.size() && (tok[after] == ' ' || tok[after] == '\t')) ++after;
                if (after < tok.size() && tok[after] == '(') {
                    dup_pos = i;
                    break;
                }
            }
        }
        if (dup_pos != std::string_view::npos && tok.back() == ')') {
            std::string_view cnt_sv = trim_ws(tok.substr(0, dup_pos));
            std::size_t lp = tok.find('(', dup_pos + 3);
            std::string_view inner = trim_ws(tok.substr(lp + 1, tok.size() - lp - 2));
            int64_t count = 0;
            if (eval_const_expr(cnt_sv, consts, ExprSyntax::Masm, count) && count > 0) {
                if (inner == "?" || inner == "0") {
                    di.zero_bytes += static_cast<uint64_t>(count) * elem_sz;
                    continue;
                }
                int64_t single_v = 0;
                if (inner.find(',') == std::string_view::npos &&
                    eval_const_expr(inner, consts, ExprSyntax::Masm, single_v)) {
                    if (single_v == 0) {
                        di.zero_bytes += static_cast<uint64_t>(count) * elem_sz;
                    } else {
                        flush_zeros();
                        int64_t capped = std::min<int64_t>(count, 16384);
                        for (int64_t k = 0; k < capped && di.bytes.size() + elem_sz <= kMaxDataBuf; ++k) {
                            append_le_uint(di.bytes, static_cast<uint64_t>(single_v),
                                           std::min<std::size_t>(elem_sz, 8));
                            if (elem_sz == 16) append_le_uint(di.bytes, 0, 8);
                        }
                    }
                    continue;
                }
                int64_t capped = std::min<int64_t>(count, 4096);
                for (int64_t k = 0; k < capped && di.bytes.size() < kMaxDataBuf; ++k) {
                    append_masm_data_items(inner, elem_sz, di, consts, depth + 1);
                }
            }
            continue;
        }

        if (tok == "?") {
            di.zero_bytes += elem_sz;
            continue;
        }
        if (tok.size() >= 2 &&
            ((tok.front() == '"' && tok.back() == '"') ||
             (tok.front() == '\'' && tok.back() == '\''))) {
            flush_zeros();
            for (std::size_t i = 1; i + 1 < tok.size(); ++i) {
                if (di.bytes.size() < kMaxDataBuf) {
                    di.bytes.push_back(static_cast<uint8_t>(tok[i]));
                }
            }
            continue;
        }
        int64_t v = 0;
        (void)eval_const_expr(tok, consts, ExprSyntax::Masm, v);
        if (v == 0 && di.bytes.empty()) {
            di.zero_bytes += elem_sz;
        } else {
            flush_zeros();
            if (di.bytes.size() + elem_sz <= kMaxDataBuf) {
                append_le_uint(di.bytes, static_cast<uint64_t>(v), std::min<std::size_t>(elem_sz, 8));
                if (elem_sz == 16) append_le_uint(di.bytes, 0, 8);
            } else {
                di.zero_bytes += elem_sz;
            }
        }
    }
}

class MasmX86_64Parser final : public DialectParser {
public:
    void parse(std::string_view raw_src, AsmModule& mod, const TranslateOptions& opts,
               TranslateStats& stats, std::vector<std::string>& /*warnings*/) override {
        mod.arch = Arch::X86_64;
        mod.detected_dialect = Dialect::MasmX86_64;
        mod.detected_os = TargetOs::Windows;

        auto pp = preprocess_source(raw_src, Dialect::MasmX86_64, opts);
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
            std::string_view interned = mod.intern(name);
            AsmFunc fn;
            fn.name = interned;
            fn.is_global = globals.contains(interned);
            cur_fn_idx = mod.functions.size();
            mod.functions.push_back(std::move(fn));
        };

        auto start_data = [&](std::string_view name) {
            std::string_view ilbl = mod.intern(name);
            mod.data_symbols.push_back(ilbl);
            AsmDataItem di;
            di.name = ilbl;
            di.section = cur_data_sec;
            di.is_mut = cur_data_mut;
            di.is_global = globals.contains(ilbl);
            cur_data_idx = mod.data_items.size();
            mod.data_items.push_back(std::move(di));
        };

        std::size_t pos = 0;
        while (pos < src.size()) {
            std::size_t nl = src.find('\n', pos);
            std::string_view raw_line =
                (nl == std::string_view::npos) ? src.substr(pos) : src.substr(pos, nl - pos);
            pos = (nl == std::string_view::npos) ? src.size() : nl + 1;
            ++stats.lines_read;

            if (!raw_line.empty() && raw_line.back() == '\r') raw_line.remove_suffix(1);
            std::string_view stmt = trim_ws(strip_masm_comment(raw_line));
            if (stmt.empty()) continue;

            // Handle leading labels (`lbl:`, `lbl::`, `@@:`)
            while (!stmt.empty()) {
                std::size_t colon = std::string_view::npos;
                for (std::size_t i = 0; i < stmt.size(); ++i) {
                    char c = stmt[i];
                    if (c == ':') { colon = i; break; }
                    if (c == ' ' || c == '\t' || c == '"' || c == '\'' || c == ',') break;
                }
                if (colon == std::string_view::npos || colon == 0) break;

                bool double_colon = (colon + 1 < stmt.size() && stmt[colon + 1] == ':');
                std::string_view lbl = trim_ws(stmt.substr(0, colon));
                stmt = trim_ws(stmt.substr(colon + (double_colon ? 2 : 1)));
                if (lbl.empty()) continue;

                if (!in_text) {
                    if (is_valid_asm_symbol(lbl)) start_data(lbl);
                    continue;
                }

                if (lbl == "@@") {
                    if (cur_fn_idx == kNone) start_fn("asm_entry");
                    AsmLabel al;
                    al.is_numeric = true;
                    al.num_id = kMasmAnonLabelId;
                    mod.functions[cur_fn_idx].items.push_back(AsmItem{al});
                    ++stats.labels_emitted;
                } else if (in_proc || lbl.front() == '.') {
                    if (cur_fn_idx == kNone) start_fn("asm_entry");
                    AsmLabel al;
                    al.name = mod.intern(lbl);
                    mod.functions[cur_fn_idx].items.push_back(AsmItem{al});
                    ++stats.labels_emitted;
                } else {
                    start_fn(lbl);
                }
            }
            if (stmt.empty()) continue;

            // Tokenize first two words
            std::size_t sp1 = stmt.find_first_of(" \t");
            std::string_view tok1 = (sp1 == std::string_view::npos) ? stmt : stmt.substr(0, sp1);
            std::string_view rest1 = (sp1 == std::string_view::npos) ? std::string_view{} : trim_ws(stmt.substr(sp1 + 1));
            std::size_t sp2 = rest1.find_first_of(" \t");
            std::string_view tok2 = (sp2 == std::string_view::npos) ? rest1 : rest1.substr(0, sp2);
            std::string_view rest2 = (sp2 == std::string_view::npos) ? std::string_view{} : trim_ws(rest1.substr(sp2 + 1));

            char b1[64], b2[64];
            std::string_view lo1 = lower_short(tok1, b1);
            std::string_view lo2 = lower_short(tok2, b2);

            // `END` directive terminates assembly of the file
            if (lo1 == "end") {
                ++stats.directives_skipped;
                break;
            }

            // Simplified segment directives
            if (lo1 == ".code") {
                ++stats.directives_skipped;
                in_text = true;
                cur_data_idx = kNone;
                continue;
            }
            if (lo1 == ".data") {
                ++stats.directives_skipped;
                in_text = false;
                in_proc = false;
                cur_fn_idx = kNone;
                cur_data_idx = kNone;
                cur_data_sec = ".data";
                cur_data_mut = true;
                continue;
            }
            if (lo1 == ".data?") {
                ++stats.directives_skipped;
                in_text = false;
                in_proc = false;
                cur_fn_idx = kNone;
                cur_data_idx = kNone;
                cur_data_sec = ".bss";
                cur_data_mut = true;
                continue;
            }
            if (lo1 == ".const") {
                ++stats.directives_skipped;
                in_text = false;
                in_proc = false;
                cur_fn_idx = kNone;
                cur_data_idx = kNone;
                cur_data_sec = ".rodata";
                cur_data_mut = false;
                continue;
            }

            // Full segment directives: `name SEGMENT ...` / `name ENDS`
            if (lo2 == "segment") {
                ++stats.directives_skipped;
                std::string full_lo = to_lower_ascii(stmt);
                if (lo1.find("text") != std::string_view::npos ||
                    lo1.find("code") != std::string_view::npos ||
                    full_lo.find("'code'") != std::string::npos ||
                    full_lo.find("\"code\"") != std::string::npos) {
                    in_text = true;
                    cur_data_idx = kNone;
                } else {
                    in_text = false;
                    in_proc = false;
                    cur_fn_idx = kNone;
                    cur_data_idx = kNone;
                    if (lo1.find("bss") != std::string_view::npos) {
                        cur_data_sec = ".bss";
                        cur_data_mut = true;
                    } else if (lo1.find("rdata") != std::string_view::npos ||
                               lo1.find("const") != std::string_view::npos ||
                               full_lo.find("readonly") != std::string::npos ||
                               full_lo.find("'const'") != std::string::npos) {
                        cur_data_sec = ".rodata";
                        cur_data_mut = false;
                    } else {
                        cur_data_sec = ".data";
                        cur_data_mut = true;
                    }
                }
                continue;
            }
            if (lo2 == "ends") {
                ++stats.directives_skipped;
                in_proc = false;
                cur_fn_idx = kNone;
                cur_data_idx = kNone;
                continue;
            }

            // `name PROC [FRAME ...]` / `name ENDP`
            if (lo2 == "proc") {
                ++stats.directives_skipped;
                in_text = true;
                in_proc = true;
                // Handle consecutive alias PROCs (e.g. `foo PROC` / `_foo PROC` in BLAKE3):
                // if the immediately preceding PROC has 0 items, keep it and skip spawning an empty stub,
                // OR if it's a normal PROC start a new function.
                if (cur_fn_idx != kNone && mod.functions[cur_fn_idx].items.empty()) {
                    // Preserve the primary non-underscore symbol name if the first was underscored
                    if (mod.functions[cur_fn_idx].name.starts_with("_") && !tok1.starts_with("_")) {
                        std::string_view interned = mod.intern(tok1);
                        mod.functions[cur_fn_idx].name = interned;
                        if (globals.contains(interned)) mod.functions[cur_fn_idx].is_global = true;
                    }
                } else {
                    start_fn(tok1);
                }
                continue;
            }
            if (lo2 == "endp") {
                ++stats.directives_skipped;
                in_proc = false;
                cur_fn_idx = kNone;
                continue;
            }
            if (lo2 == "proto" || lo2 == "label" || lo2 == "struct" || lo2 == "struc" ||
                lo2 == "union" || lo2 == "typedef") {
                ++stats.directives_skipped;
                continue;
            }

            // Symbol visibility / metadata / SEH unwind directives
            if (lo1 == "public") {
                ++stats.directives_skipped;
                std::vector<std::string_view> syms;
                split_masm_csv(rest1, syms);
                for (std::string_view s : syms) {
                    if (auto sp = s.find_first_of(" \t"); sp != std::string_view::npos) {
                        // `PUBLIC C foo` -> take last token
                        s = trim_ws(s.substr(s.find_last_of(" \t") + 1));
                    }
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
            if (lo1 == "extern" || lo1 == "extrn" || lo1 == "externdef" || lo1 == "option" ||
                lo1 == "includelib" || lo1 == "include" || lo1 == "title" || lo1 == "subtitle" ||
                lo1 == "page" || lo1 == "align" || lo1 == "even" || lo1 == "assume" ||
                lo1 == ".pushreg" || lo1 == ".allocstack" || lo1 == ".setframe" ||
                lo1 == ".savereg" || lo1 == ".savexmm128" || lo1 == ".endprolog" ||
                lo1 == ".pushframe" || lo1 == ".model" || lo1 == ".safeseh" ||
                lo1 == ".list" || lo1 == ".nolist" || lo1 == ".radix" || lo1 == "comment") {
                ++stats.directives_skipped;
                continue;
            }

            // Data directives in non-text sections
            if (!in_text) {
                if (std::size_t esz = masm_data_elem_size(lo1); esz > 0) {
                    if (cur_data_idx < mod.data_items.size()) {
                        append_masm_data_items(rest1, esz, mod.data_items[cur_data_idx], pp.consts);
                    }
                    continue;
                }
                if (std::size_t esz = masm_data_elem_size(lo2); esz > 0 && is_valid_asm_symbol(tok1)) {
                    start_data(tok1);
                    append_masm_data_items(rest2, esz, mod.data_items[cur_data_idx], pp.consts);
                    continue;
                }
                continue;
            }

            // Instruction prefixes
            bool has_lock = false;
            bool has_rep = false;
            std::string_view raw_mn = tok1;
            std::string_view ops_str = rest1;
            while (true) {
                char pbuf[64];
                std::string_view plo = lower_short(raw_mn, pbuf);
                if (plo == "lock") {
                    has_lock = true;
                } else if (plo == "rep" || plo == "repe" || plo == "repz" || plo == "repne" || plo == "repnz") {
                    has_rep = true;
                } else {
                    break;
                }
                if (ops_str.empty()) break;
                std::size_t sp = ops_str.find_first_of(" \t");
                raw_mn = (sp == std::string_view::npos) ? ops_str : ops_str.substr(0, sp);
                ops_str = (sp == std::string_view::npos) ? std::string_view{} : trim_ws(ops_str.substr(sp + 1));
            }

            if (cur_fn_idx == kNone) start_fn("asm_entry");

            AsmInst inst;
            if (keep_raw) inst.raw_line = mod.intern(stmt);

            auto norm = normalize_masm_mnemonic(raw_mn, has_lock, has_rep, mod);
            inst.mnemonic = norm.mn;
            inst.normalized = norm.normalized;

            bool is_branch = (inst.mnemonic == "jmp" || inst.mnemonic == "call" ||
                              (inst.mnemonic.size() >= 2 && inst.mnemonic[0] == 'j'));

            if (!ops_str.empty()) {
                split_masm_csv(ops_str, raw_ops);
                for (std::size_t oi = 0; oi < raw_ops.size(); ++oi) {
                    if (inst.ops.size() >= 4) {
                        inst.supported = false;
                        inst.skip_reason = "too many operands";
                        break;
                    }
                    AsmOperand op;
                    std::string_view err;
                    bool branch_op = is_branch && oi == 0;
                    if (!parse_masm_operand(raw_ops[oi], branch_op, pp.consts, mod, op, err)) {
                        inst.supported = false;
                        inst.skip_reason = err;
                        break;
                    }
                    inst.ops.push_back(op);
                }
            }

            if (inst.supported && has_lock && inst.ops.size() >= 2) {
                bool is32 = false;
                if (const auto* m = std::get_if<MemOp>(&inst.ops[0])) {
                    if (m->width == MemWidth::Dword) is32 = true;
                }
                if (const auto* r = std::get_if<RegOp>(&inst.ops[1])) {
                    if (auto pr = gen::x86_64::parse_reg(r->name);
                        pr.has_value() && gen::x86_64::reg_info(*pr).bits == 32) {
                        is32 = true;
                    }
                }
                if (is32) {
                    if (inst.mnemonic == "lock_add") inst.mnemonic = "lock_add32";
                    else if (inst.mnemonic == "lock_cmpxchg") inst.mnemonic = "lock_cmpxchg32";
                    else if (inst.mnemonic == "lock_xadd") inst.mnemonic = "lock_xadd32";
                }
            }

            mod.functions[cur_fn_idx].items.push_back(AsmItem{inst});
        }
    }
};

}  // namespace

std::unique_ptr<DialectParser> make_masm_x86_64_parser() {
    return std::make_unique<MasmX86_64Parser>();
}

}  // namespace aw::asm2aw
