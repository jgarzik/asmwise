#include "asm2aw/preprocess.hpp"
#include "asm2aw/translator.hpp"

#include "x86_64_isa.hpp"
#include "x86_64_regs.hpp"

#include <algorithm>
#include <cstring>
#include <unordered_set>

namespace aw::asm2aw {

namespace {

inline std::string_view lower_short(std::string_view s, char (&buf)[64]) noexcept {
    if (s.size() > 64) return {};
    for (std::size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        buf[i] = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
    }
    return std::string_view{buf, s.size()};
}

// Strip `;` NASM line comments while preserving single/double/backtick quoted strings.
std::string_view strip_nasm_comment(std::string_view line) noexcept {
    char quote = 0;
    for (std::size_t i = 0; i < line.size(); ++i) {
        char c = line[i];
        if (quote != 0) {
            if (quote == '`' && c == '\\' && i + 1 < line.size()) {
                ++i;
            } else if (c == quote) {
                quote = 0;
            }
            continue;
        }
        if (c == '\'' || c == '"' || c == '`') {
            quote = c;
        } else if (c == ';') {
            return line.substr(0, i);
        }
    }
    return line;
}

void split_nasm_csv(std::string_view s, std::vector<std::string_view>& out) {
    out.clear();
    int paren = 0;
    int bracket = 0;
    char quote = 0;
    std::size_t start = 0;
    for (std::size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (quote != 0) {
            if (quote == '`' && c == '\\' && i + 1 < s.size()) ++i;
            else if (c == quote) quote = 0;
            continue;
        }
        if (c == '\'' || c == '"' || c == '`') quote = c;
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

// Handle NASM `wrt ..<reloc>` modifiers: strip `wrt ..plt` on branch targets,
// reject GOT/TLS relocations (`wrt ..got`, `wrt ..gotpcrel`, `wrt ..gottpoff`, `wrt ..tls*`).
bool handle_wrt(std::string_view& s, bool allow_plt) noexcept {
    s = trim_ws(s);
    for (std::size_t i = 0; i + 4 <= s.size(); ++i) {
        char c0 = s[i];
        if (c0 != ' ' && c0 != '\t') continue;
        std::size_t j = i + 1;
        while (j < s.size() && (s[j] == ' ' || s[j] == '\t')) ++j;
        if (j + 3 < s.size() &&
            (s[j] == 'w' || s[j] == 'W') &&
            (s[j + 1] == 'r' || s[j + 1] == 'R') &&
            (s[j + 2] == 't' || s[j + 2] == 'T') &&
            (s[j + 3] == ' ' || s[j + 3] == '\t')) {
            std::string_view rel = trim_ws(s.substr(j + 3));
            char rbuf[64];
            std::string_view rlo = lower_short(rel, rbuf);
            if (allow_plt && rlo == "..plt") {
                s = trim_ws(s.substr(0, i));
                return true;
            }
            return false;
        }
    }
    return true;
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

bool parse_nasm_size_prefix(std::string_view& rest, MemWidth& width_out) noexcept {
    (void)consume_kw_prefix(rest, "strict");
    MemWidth w = MemWidth::None;
    if (consume_kw_prefix(rest, "byte")) w = MemWidth::Byte;
    else if (consume_kw_prefix(rest, "word")) w = MemWidth::Word;
    else if (consume_kw_prefix(rest, "dword")) w = MemWidth::Dword;
    else if (consume_kw_prefix(rest, "qword")) w = MemWidth::Qword;
    else if (consume_kw_prefix(rest, "oword") || consume_kw_prefix(rest, "dqword") ||
             consume_kw_prefix(rest, "xmmword")) {
        w = MemWidth::None;
    } else if (consume_kw_prefix(rest, "ymmword") || consume_kw_prefix(rest, "zmmword") ||
               consume_kw_prefix(rest, "tword")) {
        w = MemWidth::None;
        (void)consume_kw_prefix(rest, "ptr");
        return false;
    } else {
        return true;
    }
    // Tolerate optional `ptr` (YASM / hybrid style)
    (void)consume_kw_prefix(rest, "ptr");
    width_out = w;
    return true;
}

bool parse_nasm_operand(std::string_view raw, bool is_branch_target, bool default_rel,
                        const StringMap<int64_t>& consts, AsmModule& mod,
                        AsmOperand& out, std::string_view& err) {
    std::string_view rest = trim_ws(raw);
    if (rest.empty()) {
        err = "empty operand";
        return false;
    }

    // Strip branch qualifiers (`short`, `near`, `far`, `strict`)
    if (is_branch_target) {
        while (consume_kw_prefix(rest, "short") || consume_kw_prefix(rest, "near") ||
               consume_kw_prefix(rest, "strict")) {
        }
        if (consume_kw_prefix(rest, "far")) {
            err = "far branch unsupported";
            return false;
        }
    }

    MemWidth width = MemWidth::None;
    if (!parse_nasm_size_prefix(rest, width)) {
        err = "unsupported vector/tword operand width";
        return false;
    }

    // Segment override outside brackets (`fs:[...]` / `gs:[...]`)
    if (auto col = rest.find(':'); col != std::string_view::npos && rest.find('[') != std::string_view::npos) {
        err = "segment override memory operand unsupported";
        return false;
    }

    // Memory operand: `[...]`
    if (rest.size() >= 2 && rest.front() == '[' && rest.back() == ']') {
        std::string_view inner = trim_ws(rest.substr(1, rest.size() - 2));
        // Segment override inside brackets (`[fs:0x28]`)
        if (inner.find(':') != std::string_view::npos) {
            err = "segment override inside brackets unsupported";
            return false;
        }
        MemOp mem;
        mem.width = width;
        bool explicit_rel = false;
        bool explicit_abs = false;
        while (true) {
            if (consume_kw_prefix(inner, "rel")) {
                explicit_rel = true;
            } else if (consume_kw_prefix(inner, "abs")) {
                explicit_abs = true;
            } else if (consume_kw_prefix(inner, "nosplit") || consume_kw_prefix(inner, "qword") ||
                       consume_kw_prefix(inner, "dword")) {
                continue;
            } else {
                break;
            }
        }
        if (!handle_wrt(inner, false)) {
            err = "GOT/TLS wrt relocation unsupported";
            return false;
        }

        // Split inner expression by top-level `+` and `-` (respecting parentheses)
        uint64_t disp_u = 0;
        std::size_t i = 0;
        int sign = 1;
        while (i < inner.size()) {
            while (i < inner.size() && (inner[i] == ' ' || inner[i] == '\t')) ++i;
            if (i >= inner.size()) break;
            if (inner[i] == '+') { ++i; continue; }
            if (inner[i] == '-') { sign = -sign; ++i; continue; }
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

            // Check `reg * scale` or `scale * reg` (when not a pure constant expression)
            int64_t iv = 0;
            if (parse_int_literal(term, iv) || eval_const_expr(term, consts, ExprSyntax::Nasm, iv)) {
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
                    ok_scale = eval_const_expr(rhs, consts, ExprSyntax::Nasm, sc);
                } else {
                    reg_canon = lookup_x86_gpr64_canon(lower_short(rhs, rbuf));
                    if (!reg_canon.empty()) {
                        ok_scale = eval_const_expr(lhs, consts, ExprSyntax::Nasm, sc);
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
                if (sign < 0) {
                    err = "negative rip term unsupported";
                    return false;
                }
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

        if (explicit_rel || (!explicit_abs && default_rel && !mem.symbol.empty() &&
                             mem.base.empty() && mem.index.empty())) {
            mem.rip_rel = true;
        } else if (!mem.symbol.empty() && mem.base.empty() && mem.index.empty()) {
            // In 64-bit asmwise, symbol-addressed memory uses RIP-relative relocation
            mem.rip_rel = true;
        }
        mem.disp = static_cast<int64_t>(disp_u);
        out = mem;
        return true;
    }

    // Immediate constant expression
    int64_t iv = 0;
    if (parse_int_literal(rest, iv) || eval_const_expr(rest, consts, ExprSyntax::Nasm, iv)) {
        out = ImmOp{iv, {}, false};
        return true;
    }

    // Register
    std::string_view reg_canon = lookup_x86_reg_canon(rest);
    if (!reg_canon.empty()) {
        out = RegOp{reg_canon};
        return true;
    }

    if (!handle_wrt(rest, is_branch_target)) {
        err = "GOT/TLS wrt relocation unsupported";
        return false;
    }
    if (is_branch_target) {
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
    out = ImmOp{0, mod.intern(rest), false};
    return true;
}

struct NasmNormMn {
    std::string_view mn{};
    bool normalized = false;
};

NasmNormMn normalize_nasm_mnemonic(std::string_view raw_mn, bool has_lock, bool has_rep,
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

    if (m == "retn") return {"ret", true};
    if (m == "movabs") return {"mov", true};
    if (m == "sal") return {"shl", true};
    if (m == "jnb") return {"jae", true};
    if (m == "jnae") return {"jb", true};
    if (m == "jna") return {"jbe", true};
    if (m == "jnbe") return {"ja", true};
    if (m == "jnge") return {"jl", true};
    if (m == "jnl") return {"jge", true};
    if (m == "jng") return {"jle", true};
    if (m == "jnle") return {"jg", true};
    if (m == "setz") return {"sete", true};
    if (m == "setnz") return {"setne", true};
    if (m == "cmovz") return {"cmove", true};
    if (m == "cmovnz") return {"cmovne", true};

    if (auto descs = gen::x86_64::lookup_mnemonic(m); !descs.empty()) {
        return {descs[0].mnemonic, false};
    }
    return {mod.intern(m), false};
}

// Parse NASM data directive (`db`/`dw`/`dd`/`dq`/`resb`/`resw`/`resd`/`resq`/`times`)
bool handle_nasm_data(std::string_view kw_lo, std::string_view arg, std::size_t cur_data_idx,
                      AsmModule& mod, const StringMap<int64_t>& consts, int depth = 0,
                      uint32_t* work_budget = nullptr) {
    uint32_t local_budget = 16384;
    if (!work_budget) work_budget = &local_budget;
    if (depth > 8 || *work_budget == 0) return false;
    if (cur_data_idx >= mod.data_items.size()) return false;
    auto& di = mod.data_items[cur_data_idx];

    if (kw_lo == "times") {
        // `times <count> <db|dw|dd|dq|resb|...> <rest>`
        std::size_t sp = arg.find_first_of(" \t");
        if (sp == std::string_view::npos) return true;
        std::string_view count_sv = trim_ws(arg.substr(0, sp));
        std::string_view tail = trim_ws(arg.substr(sp + 1));
        int64_t count = 0;
        if (!eval_const_expr(count_sv, consts, ExprSyntax::Nasm, count) || count <= 0) return true;

        std::size_t sp2 = tail.find_first_of(" \t");
        std::string_view sub_kw = (sp2 == std::string_view::npos) ? tail : tail.substr(0, sp2);
        std::string_view sub_arg = (sp2 == std::string_view::npos) ? std::string_view{} : trim_ws(tail.substr(sp2 + 1));
        char buf[64];
        std::string_view sub_lo = lower_short(sub_kw, buf);

        // Fast zero-repeat check (e.g. `times 64 db 0`)
        if ((sub_lo == "db" || sub_lo == "dw" || sub_lo == "dd" || sub_lo == "dq") &&
            sub_arg.find(',') == std::string_view::npos) {
            int64_t v = 0;
            if (eval_const_expr(sub_arg, consts, ExprSyntax::Nasm, v) && v == 0) {
                uint64_t elem = (sub_lo == "db") ? 1u : (sub_lo == "dw") ? 2u : (sub_lo == "dd") ? 4u : 8u;
                uint64_t ucnt = static_cast<uint64_t>(count);
                uint64_t total = (ucnt > kMaxDataTotalBytes / elem) ? kMaxDataTotalBytes : (ucnt * elem);
                append_data_zeros(di, total);
                return true;
            }
        }
        int64_t capped = std::min<int64_t>(count, static_cast<int64_t>(*work_budget));
        for (int64_t i = 0; i < capped && *work_budget > 0; ++i) {
            --(*work_budget);
            if (!handle_nasm_data(sub_lo, sub_arg, cur_data_idx, mod, consts, depth + 1, work_budget)) break;
        }
        return true;
    }

    uint64_t res_elem = 0;
    if (kw_lo == "resb") res_elem = 1;
    else if (kw_lo == "resw") res_elem = 2;
    else if (kw_lo == "resd") res_elem = 4;
    else if (kw_lo == "resq") res_elem = 8;
    else if (kw_lo == "reso" || kw_lo == "resdq") res_elem = 16;
    if (res_elem > 0) {
        int64_t cnt = 0;
        if (eval_const_expr(arg, consts, ExprSyntax::Nasm, cnt) && cnt > 0) {
            uint64_t ucnt = static_cast<uint64_t>(cnt);
            uint64_t total = (ucnt > kMaxDataTotalBytes / res_elem) ? kMaxDataTotalBytes : (ucnt * res_elem);
            append_data_zeros(di, total);
        }
        return true;
    }

    std::size_t elem_sz = 0;
    if (kw_lo == "db") elem_sz = 1;
    else if (kw_lo == "dw") elem_sz = 2;
    else if (kw_lo == "dd") elem_sz = 4;
    else if (kw_lo == "dq") elem_sz = 8;
    if (elem_sz == 0) return false;

    std::vector<std::string_view> items;
    split_nasm_csv(arg, items);
    std::vector<uint8_t> tmp;
    for (std::string_view tok : items) {
        if (tok.empty()) continue;
        if (tok.size() >= 2 &&
            ((tok.front() == '"' && tok.back() == '"') ||
             (tok.front() == '\'' && tok.back() == '\'') ||
             (tok.front() == '`' && tok.back() == '`'))) {
            tmp.clear();
            if (tok.front() == '`') {
                std::string q;
                q.reserve(tok.size());
                q.push_back('"');
                q.append(tok.substr(1, tok.size() - 2));
                q.push_back('"');
                parse_quoted_bytes(q, tmp);
            } else {
                for (std::size_t i = 1; i + 1 < tok.size(); ++i) {
                    tmp.push_back(static_cast<uint8_t>(tok[i]));
                }
            }
            if (elem_sz > 1 && (tmp.size() % elem_sz) != 0) {
                tmp.resize(tmp.size() + (elem_sz - (tmp.size() % elem_sz)), 0u);
            }
            append_data_bytes(di, tmp);
            continue;
        }
        int64_t v = 0;
        (void)eval_const_expr(tok, consts, ExprSyntax::Nasm, v);
        append_data_le_uint(di, static_cast<uint64_t>(v), elem_sz);
    }
    return true;
}

bool is_nasm_data_kw(std::string_view lo) noexcept {
    return lo == "db" || lo == "dw" || lo == "dd" || lo == "dq" ||
           lo == "resb" || lo == "resw" || lo == "resd" || lo == "resq" ||
           lo == "reso" || lo == "resdq" || lo == "times";
}

class NasmX86_64Parser final : public DialectParser {
public:
    void parse(std::string_view raw_src, AsmModule& mod, const TranslateOptions& opts,
               TranslateStats& stats, std::vector<std::string>& /*warnings*/) override {
        mod.arch = Arch::X86_64;
        mod.detected_dialect = Dialect::NasmX86_64;

        auto pp = preprocess_source(raw_src, Dialect::NasmX86_64, opts);
        std::string_view src = pp.text;

        constexpr std::size_t kNone = ~std::size_t{0};
        std::unordered_set<std::string_view> globals;
        bool in_text = true;
        bool in_struc = false;
        bool pending_lock = false;
        bool default_rel = false;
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
            std::string_view stmt = trim_ws(strip_nasm_comment(raw_line));
            if (stmt.empty()) continue;

            // Unwrap bracketed NASM primitive directives like `[section .text]`, `[bits 64]`, `[default rel]`
            if (stmt.size() >= 2 && stmt.front() == '[' && stmt.back() == ']') {
                stmt = trim_ws(stmt.substr(1, stmt.size() - 2));
                if (stmt.empty()) continue;
            }

            if (in_struc) {
                char sb[64];
                std::size_t sp_s = stmt.find_first_of(" \t");
                std::string_view sw = lower_short(sp_s == std::string_view::npos ? stmt : stmt.substr(0, sp_s), sb);
                if (sw == "endstruc" || sw == "iend") in_struc = false;
                ++stats.directives_skipped;
                continue;
            }

            // Handle leading labels with `:`
            while (!stmt.empty()) {
                std::size_t colon = std::string_view::npos;
                for (std::size_t i = 0; i < stmt.size(); ++i) {
                    char c = stmt[i];
                    if (c == ':') { colon = i; break; }
                    if (c == ' ' || c == '\t' || c == '"' || c == '\'' || c == ',') break;
                }
                if (colon == std::string_view::npos || colon == 0) break;

                std::string_view lbl = trim_ws(stmt.substr(0, colon));
                stmt = trim_ws(stmt.substr(colon + 1));
                if (lbl.empty()) continue;

                if (!in_text) {
                    if (is_valid_asm_symbol(lbl)) start_data(lbl);
                    continue;
                }

                // Local label (`.loop` or `.Lmac_*`) vs function label
                if (lbl.front() == '.') {
                    if (cur_fn_idx == kNone) start_fn("asm_entry");
                    AsmLabel al;
                    al.name = mod.intern(lbl);
                    mod.functions[cur_fn_idx].items.push_back(AsmItem{al});
                    ++stats.labels_emitted;
                } else {
                    std::string_view ilbl = mod.intern(lbl);
                    if (cur_fn_idx == kNone || globals.contains(ilbl)) {
                        start_fn(lbl);
                    } else {
                        AsmLabel al;
                        al.name = ilbl;
                        mod.functions[cur_fn_idx].items.push_back(AsmItem{al});
                        ++stats.labels_emitted;
                    }
                }
            }
            if (stmt.empty()) continue;

            // Extract first token + remainder
            std::size_t sp = stmt.find_first_of(" \t");
            std::string_view tok1 = (sp == std::string_view::npos) ? stmt : stmt.substr(0, sp);
            std::string_view rest = (sp == std::string_view::npos) ? std::string_view{} : trim_ws(stmt.substr(sp + 1));
            char kw_buf[64];
            std::string_view kw_lo = lower_short(tok1, kw_buf);

            // Section / segment directives
            if (kw_lo == "section" || kw_lo == "segment") {
                ++stats.directives_skipped;
                std::size_t sp2 = rest.find_first_of(" \t,");
                std::string_view sec = (sp2 == std::string_view::npos) ? rest : rest.substr(0, sp2);
                std::string sec_lo = to_lower_ascii(sec);
                std::string rest_lo = to_lower_ascii(rest);
                if (sec_lo.find("__text") != std::string::npos || sec_lo.find("__data") != std::string::npos) {
                    mod.detected_os = TargetOs::MacOS;
                }
                if (sec_lo.find(".pdata") != std::string::npos || sec_lo.find(".xdata") != std::string::npos) {
                    mod.detected_os = TargetOs::Windows;
                }
                if (sec_lo.starts_with(".text") || sec_lo == "code" || sec_lo == "seg_text" ||
                    sec_lo.ends_with("_text") || sec_lo.find("__text") != std::string::npos ||
                    rest_lo.find(" exec") != std::string::npos) {
                    in_text = true;
                    cur_data_idx = kNone;
                } else {
                    in_text = false;
                    cur_fn_idx = kNone;
                    cur_data_idx = kNone;
                    if (sec_lo.find("bss") != std::string::npos) {
                        cur_data_sec = ".bss";
                        cur_data_mut = true;
                    } else if (sec_lo.find("rodata") != std::string::npos ||
                               sec_lo.find("rdata") != std::string::npos ||
                               sec_lo.find("const") != std::string::npos) {
                        cur_data_sec = ".rodata";
                        cur_data_mut = false;
                    } else {
                        cur_data_sec = ".data";
                        cur_data_mut = true;
                    }
                }
                continue;
            }

            if (kw_lo == "default") {
                ++stats.directives_skipped;
                char dbuf[64];
                std::string_view darg = lower_short(rest, dbuf);
                if (darg == "rel") default_rel = true;
                else if (darg == "abs") default_rel = false;
                continue;
            }

            if (kw_lo == "global" || kw_lo == "export") {
                ++stats.directives_skipped;
                std::vector<std::string_view> syms;
                split_nasm_csv(rest, syms);
                for (std::string_view s : syms) {
                    if (auto col = s.find(':'); col != std::string_view::npos) s = trim_ws(s.substr(0, col));
                    if (auto sp3 = s.find_first_of(" \t"); sp3 != std::string_view::npos) s = s.substr(0, sp3);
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

            if (kw_lo == "struc" || kw_lo == "istruc") {
                ++stats.directives_skipped;
                in_struc = true;
                continue;
            }
            if (kw_lo == "extern" || kw_lo == "bits" || kw_lo == "use64" || kw_lo == "use32" ||
                kw_lo == "cpu" || kw_lo == "align" || kw_lo == "alignb" || kw_lo == "org" ||
                kw_lo == "static" || kw_lo == "absolute" || kw_lo == "endstruc" ||
                kw_lo == "iend" || kw_lo == "at" || kw_lo == "warning" ||
                kw_lo == "pragma" || kw_lo == "map") {
                ++stats.directives_skipped;
                continue;
            }

            if (kw_lo == "common") {
                std::size_t sp2 = rest.find_first_of(" \t");
                if (sp2 != std::string_view::npos) {
                    std::string_view cname = trim_ws(rest.substr(0, sp2));
                    std::string_view csz = trim_ws(rest.substr(sp2 + 1));
                    if (auto col = cname.find(':'); col != std::string_view::npos) cname = cname.substr(0, col);
                    int64_t sz = 0;
                    if (is_valid_asm_symbol(cname) && eval_const_expr(csz, pp.consts, ExprSyntax::Nasm, sz) && sz > 0) {
                        AsmDataItem di;
                        di.name = mod.intern(cname);
                        di.section = ".bss";
                        di.is_mut = true;
                        di.is_global = true;
                        di.zero_bytes = static_cast<uint64_t>(sz);
                        mod.data_items.push_back(std::move(di));
                    }
                }
                continue;
            }

            // Colonless data label (`table dq 1, 2` or `buf resb 64`)
            if (!in_text) {
                if (is_nasm_data_kw(kw_lo)) {
                    (void)handle_nasm_data(kw_lo, rest, cur_data_idx, mod, pp.consts);
                    continue;
                }
                if (!rest.empty() && is_valid_asm_symbol(tok1)) {
                    std::size_t sp2 = rest.find_first_of(" \t");
                    std::string_view tok2 = (sp2 == std::string_view::npos) ? rest : rest.substr(0, sp2);
                    std::string_view rest2 = (sp2 == std::string_view::npos) ? std::string_view{} : trim_ws(rest.substr(sp2 + 1));
                    char k2buf[64];
                    std::string_view k2lo = lower_short(tok2, k2buf);
                    if (is_nasm_data_kw(k2lo)) {
                        start_data(tok1);
                        (void)handle_nasm_data(k2lo, rest2, cur_data_idx, mod, pp.consts);
                        continue;
                    }
                }
                continue;
            }

            // Instruction prefixes
            bool has_lock = pending_lock;
            pending_lock = false;
            bool has_rep = false;
            bool has_repne = false;
            std::string_view raw_mn = tok1;
            std::string_view ops_str = rest;
            bool standalone_lock = false;
            while (true) {
                char pbuf[64];
                std::string_view plo = lower_short(raw_mn, pbuf);
                if (plo == "lock") {
                    has_lock = true;
                    if (ops_str.empty()) {
                        standalone_lock = true;
                        break;
                    }
                } else if (plo == "rep" || plo == "repe" || plo == "repz") {
                    has_rep = true;
                } else if (plo == "repne" || plo == "repnz") {
                    has_repne = true;
                } else if (plo == "bnd" || plo == "notrack") {
                    // ignore hint prefix
                } else {
                    break;
                }
                if (ops_str.empty()) break;
                std::size_t sp2 = ops_str.find_first_of(" \t");
                raw_mn = (sp2 == std::string_view::npos) ? ops_str : ops_str.substr(0, sp2);
                ops_str = (sp2 == std::string_view::npos) ? std::string_view{} : trim_ws(ops_str.substr(sp2 + 1));
            }
            if (standalone_lock) {
                pending_lock = true;
                continue;
            }

            if (cur_fn_idx == kNone) start_fn("asm_entry");

            // Handle `times N nop` in `.text`; record unsupported `times` as skipped
            {
                char tbuf[64];
                if (lower_short(raw_mn, tbuf) == "times") {
                    std::size_t sp2 = ops_str.find_first_of(" \t");
                    if (sp2 != std::string_view::npos) {
                        int64_t cnt = 0;
                        std::string_view cnt_sv = trim_ws(ops_str.substr(0, sp2));
                        std::string_view body = trim_ws(ops_str.substr(sp2 + 1));
                        if (eval_const_expr(cnt_sv, pp.consts, ExprSyntax::Nasm, cnt) && cnt > 0 && cnt <= 64) {
                            char bbuf[64];
                            if (lower_short(body, bbuf) == "nop") {
                                for (int64_t k = 0; k < cnt; ++k) {
                                    AsmInst ni;
                                    ni.mnemonic = "nop";
                                    ni.normalized = true;
                                    mod.functions[cur_fn_idx].items.push_back(AsmItem{ni});
                                }
                                continue;
                            }
                        }
                    }
                    AsmInst bad;
                    if (keep_raw) bad.raw_line = mod.intern(stmt);
                    bad.mnemonic = "times";
                    bad.supported = false;
                    bad.skip_reason = "unsupported times in .text";
                    mod.functions[cur_fn_idx].items.push_back(AsmItem{bad});
                    continue;
                }
            }

            AsmInst inst;
            if (keep_raw) inst.raw_line = mod.intern(stmt);

            auto norm = normalize_nasm_mnemonic(raw_mn, has_lock, has_rep && !has_repne, mod);
            inst.mnemonic = norm.mn;
            inst.normalized = norm.normalized;

            if ((has_rep || has_repne) && inst.mnemonic != "ret" && inst.mnemonic != "pause") {
                inst.supported = false;
                inst.skip_reason = "rep/repne prefix unsupported";
                mod.functions[cur_fn_idx].items.push_back(AsmItem{inst});
                continue;
            }

            bool is_branch = (inst.mnemonic == "jmp" || inst.mnemonic == "call" ||
                              (inst.mnemonic.size() >= 2 && inst.mnemonic[0] == 'j'));

            if (!ops_str.empty()) {
                split_nasm_csv(ops_str, raw_ops);
                for (std::size_t oi = 0; oi < raw_ops.size(); ++oi) {
                    if (inst.ops.size() >= 4) {
                        inst.supported = false;
                        inst.skip_reason = "too many operands";
                        break;
                    }
                    AsmOperand op;
                    std::string_view err;
                    bool branch_op = is_branch && oi == 0;
                    if (!parse_nasm_operand(raw_ops[oi], branch_op, default_rel, pp.consts, mod, op, err)) {
                        inst.supported = false;
                        inst.skip_reason = err;
                        break;
                    }
                    inst.ops.push_back(op);
                }
            }

            // Refine 32-bit lock_* forms when mem width is dword or src reg is 32-bit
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

std::unique_ptr<DialectParser> make_nasm_x86_64_parser() {
    return std::make_unique<NasmX86_64Parser>();
}

}  // namespace aw::asm2aw
