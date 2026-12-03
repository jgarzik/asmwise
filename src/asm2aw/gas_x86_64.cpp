#include "asm2aw/preprocess.hpp"
#include "asm2aw/translator.hpp"

#include "x86_64_isa.hpp"
#include "x86_64_regs.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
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

// Fast comment stripper: returns a zero-copy slice of `line` in the common case
// (no block comments, no quotes with inline comments), using `scratch` only when needed.
std::string_view strip_line_comments(std::string_view line, bool& in_block_comment,
                                     std::string& scratch) {
    if (!in_block_comment) {
        // Fast scan: if no '"', '/', '#', return trimmed line with zero copies!
        const char* p = line.data();
        const std::size_t n = line.size();
        bool need_slow = false;
        std::size_t cut = n;
        for (std::size_t i = 0; i < n; ++i) {
            char c = p[i];
            if (c == '"') {
                need_slow = true;
                break;
            }
            if (c == '#') {
                cut = i;
                break;
            }
            if (c == '/' && i + 1 < n) {
                if (p[i + 1] == '/') {
                    cut = i;
                    break;
                }
                if (p[i + 1] == '*') {
                    need_slow = true;
                    break;
                }
            }
        }
        if (!need_slow) {
            return line.substr(0, cut);
        }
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
            if (c == '\\' && i + 1 < line.size()) {
                scratch.push_back(line[++i]);
            } else if (c == '"') {
                in_str = false;
            }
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
        if (c == '#') {
            break;
        }
        scratch.push_back(c);
    }
    return scratch;
}

void split_statements(std::string_view s, std::vector<std::string_view>& parts) {
    parts.clear();
    if (s.find(';') == std::string_view::npos) {
        auto t = trim_ws(s);
        if (!t.empty()) parts.push_back(t);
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
        if (c == '"') {
            in_str = true;
        } else if (c == ';') {
            auto part = trim_ws(s.substr(start, i - start));
            if (!part.empty()) parts.push_back(part);
            start = i + 1;
        }
    }
    auto tail = trim_ws(s.substr(start));
    if (!tail.empty()) parts.push_back(tail);
}

void split_operands(std::string_view s, std::vector<std::string_view>& out) {
    out.clear();
    int paren = 0;
    int bracket = 0;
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

std::string_view strip_sym_modifier(std::string_view s) noexcept {
    auto at = s.find('@');
    if (at != std::string_view::npos) return s.substr(0, at);
    return s;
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

std::string_view lookup_x86_reg_canon(std::string_view r) noexcept {
    char buf[64];
    std::string_view lo = lower_short(r, buf);
    if (lo.empty()) return {};
    if (auto pr = gen::x86_64::parse_reg(lo)) {
        return gen::x86_64::reg_info(*pr).name;
    }
    return {};
}

std::string_view lookup_x86_gpr64_canon(std::string_view r) noexcept {
    char buf[64];
    std::string_view lo = lower_short(r, buf);
    if (lo.empty()) return {};
    if (auto pr = gen::x86_64::parse_reg(lo)) {
        const auto& info = gen::x86_64::reg_info(*pr);
        if (info.bank == gen::x86_64::RegBank::Gpr && info.bits == 64) {
            return info.name;
        }
    }
    return {};
}

bool is_all_digits(std::string_view s) noexcept {
    if (s.empty()) return false;
    for (char c : s) {
        if (!is_digit(c)) return false;
    }
    return true;
}

bool is_branch_mnemonic(std::string_view m) noexcept {
    if (m == "call" || m == "jmp") return true;
    if (m.size() >= 2 && m[0] == 'j') {
        auto descs = gen::x86_64::lookup_mnemonic(m);
        for (const auto& d : descs) {
            if (d.flow == gen::FlowKind::BranchCond || d.flow == gen::FlowKind::BranchUncond) {
                return true;
            }
        }
    }
    return false;
}

bool parse_att_operand(std::string_view raw, bool is_branch_target, AsmModule& mod,
                       const StringMap<int64_t>& consts,
                       std::vector<std::string_view>& mem_parts, AsmOperand& out,
                       std::string_view& err) {
    raw = trim_ws(raw);
    if (raw.empty()) {
        err = "empty operand";
        return false;
    }

    bool indirect_star = false;
    if (raw.front() == '*') {
        indirect_star = true;
        raw = trim_ws(raw.substr(1));
        if (raw.empty()) {
            err = "empty indirect operand";
            return false;
        }
    }

    if (raw.find(':') != std::string_view::npos) {
        err = "segment override unsupported";
        return false;
    }

    if (raw.front() == '%') {
        std::string_view canon = lookup_x86_reg_canon(raw.substr(1));
        if (canon.empty()) {
            err = "unsupported register";
            return false;
        }
        out = RegOp{canon};
        return true;
    }

    if (raw.front() == '$') {
        auto imm_s = trim_ws(raw.substr(1));
        int64_t val = 0;
        if (parse_int_literal(imm_s, val) || eval_const_expr(imm_s, consts, ExprSyntax::Gas, val)) {
            out = ImmOp{val, {}, false};
            return true;
        }
        if (imm_s.find("@GOT") != std::string_view::npos ||
            imm_s.find("@TLS") != std::string_view::npos ||
            imm_s.find("@TPOFF") != std::string_view::npos) {
            err = "GOT/TLS relocation unsupported";
            return false;
        }
        auto sym = strip_sym_modifier(imm_s);
        if (is_valid_asm_symbol(sym)) {
            out = ImmOp{0, mod.intern(sym), false};
            return true;
        }
        err = "unsupported immediate expression";
        return false;
    }

    auto rparen = raw.rfind(')');
    if (rparen != std::string_view::npos) {
        // Match `(` backwards from trailing `)` so parenthesized displacements like `(4+8)(%rbp)` work!
        int pdepth = 0;
        std::size_t lparen = std::string_view::npos;
        for (std::size_t i = rparen; ; --i) {
            if (raw[i] == ')') ++pdepth;
            else if (raw[i] == '(') {
                if (--pdepth == 0) { lparen = i; break; }
            }
            if (i == 0) break;
        }
        if (lparen == std::string_view::npos) {
            err = "malformed memory operand";
            return false;
        }
        MemOp mem;
        auto disp_part = trim_ws(raw.substr(0, lparen));
        if (!disp_part.empty()) {
            int64_t d = 0;
            if (parse_int_literal(disp_part, d) ||
                eval_const_expr(disp_part, consts, ExprSyntax::Gas, d)) {
                mem.disp = d;
            } else {
                if (disp_part.find("@GOT") != std::string_view::npos ||
                    disp_part.find("@TLS") != std::string_view::npos ||
                    disp_part.find("@TPOFF") != std::string_view::npos) {
                    err = "GOT/TLS relocation unsupported";
                    return false;
                }
                auto plus = disp_part.find('+');
                auto minus = disp_part.find('-', 1);
                if (plus != std::string_view::npos) {
                    int64_t off = 0;
                    auto sym = strip_sym_modifier(trim_ws(disp_part.substr(0, plus)));
                    auto rhs = trim_ws(disp_part.substr(plus + 1));
                    if (is_valid_asm_symbol(sym) &&
                        (parse_int_literal(rhs, off) || eval_const_expr(rhs, consts, ExprSyntax::Gas, off))) {
                        mem.symbol = mod.intern(sym);
                        mem.disp = off;
                    } else {
                        err = "complex symbolic displacement";
                        return false;
                    }
                } else if (minus != std::string_view::npos) {
                    int64_t off = 0;
                    auto sym = strip_sym_modifier(trim_ws(disp_part.substr(0, minus)));
                    auto rhs = trim_ws(disp_part.substr(minus + 1));
                    if (is_valid_asm_symbol(sym) &&
                        (parse_int_literal(rhs, off) || eval_const_expr(rhs, consts, ExprSyntax::Gas, off))) {
                        mem.symbol = mod.intern(sym);
                        mem.disp = static_cast<int64_t>(0u - static_cast<uint64_t>(off));
                    } else {
                        err = "complex symbolic displacement";
                        return false;
                    }
                } else {
                    auto sym = strip_sym_modifier(disp_part);
                    if (!is_valid_asm_symbol(sym)) {
                        err = "invalid memory symbol";
                        return false;
                    }
                    mem.symbol = mod.intern(sym);
                }
            }
        }

        if (!trim_ws(raw.substr(rparen + 1)).empty()) {
            err = "trailing tokens after ')'";
            return false;
        }
        auto inner = raw.substr(lparen + 1, rparen - lparen - 1);
        split_operands(inner, mem_parts);
        if (mem_parts.size() > 3) {
            err = "too many parts in memory operand";
            return false;
        }
        if (mem_parts.size() >= 1 && !mem_parts[0].empty()) {
            auto b = trim_ws(mem_parts[0]);
            if (b.front() == '%') b.remove_prefix(1);
            char buf[64];
            std::string_view bl = lower_short(b, buf);
            if (bl == "rip") {
                mem.rip_rel = true;
            } else {
                std::string_view canon = lookup_x86_gpr64_canon(bl);
                if (canon.empty()) {
                    err = "unsupported base register";
                    return false;
                }
                mem.base = canon;
            }
        }
        if (mem_parts.size() >= 2 && !mem_parts[1].empty()) {
            auto ix = trim_ws(mem_parts[1]);
            if (ix.front() == '%') ix.remove_prefix(1);
            std::string_view canon = lookup_x86_gpr64_canon(ix);
            if (canon.empty() || canon == "rsp") {
                err = "unsupported index register";
                return false;
            }
            mem.index = canon;
        }
        if (mem_parts.size() >= 3 && !mem_parts[2].empty()) {
            int64_t sc = 1;
            if (!parse_int_literal(mem_parts[2], sc) || (sc != 1 && sc != 2 && sc != 4 && sc != 8)) {
                err = "unsupported SIB scale";
                return false;
            }
            mem.scale = static_cast<uint8_t>(sc);
        }
        out = mem;
        return true;
    }

    if (is_branch_target && !indirect_star) {
        uint32_t num = 0;
        bool is_fwd = false;
        if (is_numeric_label_ref(raw, num, is_fwd)) {
            LabelOp lop;
            lop.is_local = true;
            lop.is_num_fwd = is_fwd;
            lop.is_num_bwd = !is_fwd;
            lop.num_label = num;
            out = lop;
            return true;
        }
        auto sym = strip_sym_modifier(raw);
        if (!is_valid_asm_symbol(sym)) {
            err = "invalid branch target symbol";
            return false;
        }
        LabelOp lop;
        lop.name = mod.intern(sym);
        lop.is_local = (sym.front() == '.');
        out = lop;
        return true;
    }

    int64_t abs_val = 0;
    if (parse_int_literal(raw, abs_val)) {
        MemOp mem;
        mem.disp = abs_val;
        out = mem;
        return true;
    }
    if (raw.find("@GOT") != std::string_view::npos || raw.find("@TLS") != std::string_view::npos) {
        err = "GOT/TLS relocation unsupported";
        return false;
    }
    auto sym = strip_sym_modifier(raw);
    if (!is_valid_asm_symbol(sym)) {
        err = "invalid memory symbol";
        return false;
    }
    MemOp mem;
    mem.symbol = mod.intern(sym);
    mem.rip_rel = true;
    out = mem;
    return true;
}

bool parse_intel_operand(std::string_view raw, bool is_branch_target, AsmModule& mod,
                         const StringMap<int64_t>& consts,
                         AsmOperand& out, std::string_view& err) {
    raw = trim_ws(raw);
    if (raw.empty()) {
        err = "empty operand";
        return false;
    }
    if (raw.find(':') != std::string_view::npos) {
        std::string lo = to_lower_ascii(raw);
        auto pos = lo.find("offset flat:");
        if (pos != std::string::npos) {
            auto sym = strip_sym_modifier(trim_ws(raw.substr(pos + 12)));
            if (!is_valid_asm_symbol(sym)) {
                err = "invalid symbol in OFFSET FLAT";
                return false;
            }
            out = ImmOp{0, mod.intern(sym), false};
            return true;
        }
        err = "segment/modifier prefix unsupported";
        return false;
    }

    MemWidth width = MemWidth::None;
    std::string_view rest = raw;
    {
        auto sp = rest.find_first_of(" \t");
        if (sp != std::string_view::npos) {
            char buf[64];
            std::string_view first = lower_short(rest.substr(0, sp), buf);
            if (first == "byte") { width = MemWidth::Byte; rest = trim_ws(rest.substr(sp)); }
            else if (first == "word") { width = MemWidth::Word; rest = trim_ws(rest.substr(sp)); }
            else if (first == "dword") { width = MemWidth::Dword; rest = trim_ws(rest.substr(sp)); }
            else if (first == "qword") { width = MemWidth::Qword; rest = trim_ws(rest.substr(sp)); }
            else if (first == "xmmword" || first == "oword" || first == "ymmword" || first == "zmmword") {
                rest = trim_ws(rest.substr(sp));
            }
            auto sp2 = rest.find_first_of(" \t");
            if (sp2 != std::string_view::npos && lower_short(rest.substr(0, sp2), buf) == "ptr") {
                rest = trim_ws(rest.substr(sp2));
            }
        }
    }

    if (rest.empty()) {
        err = "empty operand after size prefix";
        return false;
    }

    // Support both `[...]` and GCC `-masm=intel` `sym[rip]` / `-8[rbp]` forms
    if (auto lbr = rest.find('['); lbr != std::string_view::npos) {
        auto rb = rest.rfind(']');
        if (rb == std::string_view::npos || rb < lbr) {
            err = "unclosed '[' in memory operand";
            return false;
        }
        if (!trim_ws(rest.substr(rb + 1)).empty()) {
            err = "trailing tokens after ']'";
            return false;
        }
        auto prefix = trim_ws(rest.substr(0, lbr));
        auto inner = trim_ws(rest.substr(lbr + 1, rb - lbr - 1));
        MemOp mem;
        mem.width = width;
        uint64_t disp_u = 0;

        if (!prefix.empty()) {
            if (prefix.find("@GOT") != std::string_view::npos ||
                prefix.find("@TLS") != std::string_view::npos ||
                prefix.find("@TPOFF") != std::string_view::npos) {
                err = "GOT/TLS relocation unsupported";
                return false;
            }
            int64_t piv = 0;
            if (parse_int_literal(prefix, piv) || eval_const_expr(prefix, consts, ExprSyntax::Gas, piv)) {
                disp_u += static_cast<uint64_t>(piv);
            } else {
                auto psym = strip_sym_modifier(prefix);
                if (!is_valid_asm_symbol(psym)) {
                    err = "unsupported memory prefix before '['";
                    return false;
                }
                mem.symbol = mod.intern(psym);
            }
        }

        std::size_t i = 0;
        int64_t sign = 1;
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
            auto term = trim_ws(inner.substr(start, i - start));
            if (term.empty()) continue;

            if (term.find("@GOT") != std::string_view::npos ||
                term.find("@TLS") != std::string_view::npos ||
                term.find("@TPOFF") != std::string_view::npos) {
                err = "GOT/TLS relocation unsupported";
                return false;
            }

            // Evaluate pure constant expressions BEFORE checking `*` so `[rbp + 4*8]` works!
            int64_t iv = 0;
            if (parse_int_literal(term, iv) || eval_const_expr(term, consts, ExprSyntax::Gas, iv)) {
                uint64_t uiv = static_cast<uint64_t>(iv);
                disp_u = (sign < 0) ? (disp_u - uiv) : (disp_u + uiv);
                sign = 1;
                continue;
            }

            auto star = term.find('*');
            if (star != std::string_view::npos) {
                auto lhs = trim_ws(term.substr(0, star));
                auto rhs = trim_ws(term.substr(star + 1));
                int64_t sc = 1;
                std::string_view reg_raw;
                if (parse_int_literal(rhs, sc) || eval_const_expr(rhs, consts, ExprSyntax::Gas, sc)) {
                    reg_raw = lhs;
                } else if (parse_int_literal(lhs, sc) || eval_const_expr(lhs, consts, ExprSyntax::Gas, sc)) {
                    reg_raw = rhs;
                } else {
                    err = "unsupported scaled term";
                    return false;
                }
                std::string_view canon = lookup_x86_gpr64_canon(reg_raw);
                if (sign < 0 || (sc != 1 && sc != 2 && sc != 4 && sc != 8) ||
                    canon.empty() || canon == "rsp") {
                    err = "unsupported index/scale";
                    return false;
                }
                if (!mem.index.empty()) {
                    err = "duplicate index register";
                    return false;
                }
                mem.index = canon;
                mem.scale = static_cast<uint8_t>(sc);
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

            auto sym = strip_sym_modifier(term);
            if (sign < 0 || !mem.symbol.empty() || !is_valid_asm_symbol(sym)) {
                err = "unsupported symbolic address expression";
                return false;
            }
            mem.symbol = mod.intern(sym);
            sign = 1;
        }
        if (!mem.symbol.empty() && mem.base.empty() && mem.index.empty()) {
            mem.rip_rel = true;
        }
        mem.disp = static_cast<int64_t>(disp_u);
        out = mem;
        return true;
    }

    int64_t iv = 0;
    if (parse_int_literal(rest, iv) || eval_const_expr(rest, consts, ExprSyntax::Gas, iv)) {
        out = ImmOp{iv, {}, false};
        return true;
    }

    std::string_view reg_canon = lookup_x86_reg_canon(rest);
    if (!reg_canon.empty()) {
        out = RegOp{reg_canon};
        return true;
    }

    if (is_branch_target) {
        uint32_t num = 0;
        bool is_fwd = false;
        if (is_numeric_label_ref(rest, num, is_fwd)) {
            LabelOp lop;
            lop.is_local = true;
            lop.is_num_fwd = is_fwd;
            lop.is_num_bwd = !is_fwd;
            lop.num_label = num;
            out = lop;
            return true;
        }
        auto sym = strip_sym_modifier(rest);
        if (!is_valid_asm_symbol(sym)) {
            err = "invalid branch target symbol";
            return false;
        }
        LabelOp lop;
        lop.name = mod.intern(sym);
        lop.is_local = (sym.front() == '.');
        out = lop;
        return true;
    }

    if (rest.find("@GOT") != std::string_view::npos ||
        rest.find("@TLS") != std::string_view::npos ||
        rest.find("@TPOFF") != std::string_view::npos) {
        err = "GOT/TLS relocation unsupported";
        return false;
    }
    auto sym = strip_sym_modifier(rest);
    if (!is_valid_asm_symbol(sym)) {
        err = "unsupported operand";
        return false;
    }
    if (width != MemWidth::None) {
        MemOp mem;
        mem.width = width;
        mem.rip_rel = true;
        mem.symbol = mod.intern(sym);
        out = mem;
        return true;
    }
    out = ImmOp{0, mod.intern(sym), false};
    return true;
}

struct NormalizedMn {
    std::string_view mn{};
    MemWidth width = MemWidth::None;
    bool normalized = false;
    bool force_nop = false;
};

NormalizedMn normalize_x86_mnemonic(std::string_view raw_mn, bool att_mode, bool has_lock,
                                    bool has_rep, AsmModule& mod) {
    char buf[64];
    std::string_view m = lower_short(raw_mn, buf);
    if (m.empty()) {
        return {mod.intern(to_lower_ascii(raw_mn)), MemWidth::None, false, false};
    }

    NormalizedMn res{m, MemWidth::None, false, false};

    if (has_rep && (m == "ret" || m == "retq")) return {"ret", MemWidth::None, true, false};
    if (has_rep && (m == "nop" || m == "pause")) return {"pause", MemWidth::None, true, false};
    if (has_lock) {
        if (m == "addq") return {"lock_add", MemWidth::Qword, true, false};
        if (m == "addl") return {"lock_add32", MemWidth::Dword, true, false};
        if (m == "add") return {"lock_add", MemWidth::None, true, false};
        if (m == "subq") return {"lock_sub", MemWidth::Qword, true, false};
        if (m == "sub") return {"lock_sub", MemWidth::None, true, false};
        if (m == "cmpxchgq") return {"lock_cmpxchg", MemWidth::Qword, true, false};
        if (m == "cmpxchgl") return {"lock_cmpxchg32", MemWidth::Dword, true, false};
        if (m == "cmpxchg") return {"lock_cmpxchg", MemWidth::None, true, false};
        if (m == "xaddq") return {"lock_xadd", MemWidth::Qword, true, false};
        if (m == "xaddl") return {"lock_xadd32", MemWidth::Dword, true, false};
        if (m == "xadd") return {"lock_xadd", MemWidth::None, true, false};
        std::string tmp = "lock_";
        tmp.append(m);
        return {mod.intern(tmp), MemWidth::None, true, false};
    }

    if (m == "retq") return {"ret", MemWidth::None, true, false};
    if (m == "callq") return {"call", MemWidth::None, true, false};
    if (m == "jmpq") return {"jmp", MemWidth::None, true, false};
    if (m == "leaveq") return {"leave", MemWidth::None, true, false};
    if (m == "cqto") return {"cqo", MemWidth::None, true, false};
    if (m == "cltd") return {"cdq", MemWidth::None, true, false};
    if (m == "movabsq" || m == "movabs") return {"mov", MemWidth::Qword, true, false};
    if (m == "movzbq" || m == "movzbl" || m == "movzbw") return {"movzx", MemWidth::Byte, true, false};
    if (m == "movzwq" || m == "movzwl") return {"movzx", MemWidth::Word, true, false};
    if (m == "movsbq" || m == "movsbl" || m == "movsbw") return {"movsx", MemWidth::Byte, true, false};
    if (m == "movswq" || m == "movswl") return {"movsx", MemWidth::Word, true, false};
    if (m == "movslq") return {"movsxd", MemWidth::Dword, true, false};
    if (m == "nopl" || m == "nopw" || m == "nopq") return {"nop", MemWidth::None, true, true};
    if (m == "sal" || m == "salq" || m == "sall" || m == "salw" || m == "salb") {
        MemWidth w = MemWidth::None;
        if (m.size() == 4) {
            if (m[3] == 'q') w = MemWidth::Qword;
            else if (m[3] == 'l') w = MemWidth::Dword;
            else if (m[3] == 'w') w = MemWidth::Word;
            else if (m[3] == 'b') w = MemWidth::Byte;
        }
        return {"shl", w, true, false};
    }

    if (m == "jnb") return {"jae", MemWidth::None, true, false};
    if (m == "jnae") return {"jb", MemWidth::None, true, false};
    if (m == "jna") return {"jbe", MemWidth::None, true, false};
    if (m == "jnbe") return {"ja", MemWidth::None, true, false};
    if (m == "jnge") return {"jl", MemWidth::None, true, false};
    if (m == "jnl") return {"jge", MemWidth::None, true, false};
    if (m == "jng") return {"jle", MemWidth::None, true, false};
    if (m == "jnle") return {"jg", MemWidth::None, true, false};
    if (m == "setz") return {"sete", MemWidth::None, true, false};
    if (m == "setnz") return {"setne", MemWidth::None, true, false};
    if (m == "cmovz" || m == "cmoveq" || m == "cmovzq") return {"cmove", MemWidth::None, true, false};
    if (m == "cmovnz" || m == "cmovneq" || m == "cmovnzq") return {"cmovne", MemWidth::None, true, false};

    if (att_mode && m == "movq") {
        return {"mov", MemWidth::Qword, true, false};
    }

    // Direct ISA hit -> return static mnemonic string_view from ISA table (zero interning!)
    if (auto descs = gen::x86_64::lookup_mnemonic(m); !descs.empty()) {
        res.mn = descs[0].mnemonic;
        return res;
    }

    if (att_mode && m.size() >= 3) {
        char last = m.back();
        MemWidth w = MemWidth::None;
        if (last == 'q') w = MemWidth::Qword;
        else if (last == 'l') w = MemWidth::Dword;
        else if (last == 'w') w = MemWidth::Word;
        else if (last == 'b') w = MemWidth::Byte;
        if (w != MemWidth::None) {
            std::string_view base = m.substr(0, m.size() - 1);
            if (auto descs = gen::x86_64::lookup_mnemonic(base); !descs.empty()) {
                return {descs[0].mnemonic, w, true, false};
            }
        }
    }

    res.mn = mod.intern(m);
    return res;
}

class GasX86_64Parser final : public DialectParser {
public:
    explicit GasX86_64Parser(bool intel_default) : intel_mode_(intel_default) {}

    void parse(std::string_view raw_src, AsmModule& mod, const TranslateOptions& opts,
               TranslateStats& stats, std::vector<std::string>& warnings) override {
        Dialect d = intel_mode_ ? Dialect::GasIntelX86_64 : Dialect::GasAttX86_64;
        mod.arch = Arch::X86_64;
        mod.detected_dialect = d;

        auto pp = preprocess_source(raw_src, d, opts);
        std::string_view src = pp.text;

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
            std::string_view cleaned = strip_line_comments(raw_line, in_block_comment, comment_scratch);
            if (cleaned.empty()) continue;

            split_statements(cleaned, stmts);
            for (std::string_view stmt : stmts) {
                stmt = trim_ws(stmt);
                if (stmt.empty()) continue;

                // Handle one or more leading labels (`foo:` or `.L1:` or `1:`)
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

                // Assembler directives
                if (stmt.front() == '.') {
                    auto sp = stmt.find_first_of(" \t");
                    char dbuf[64];
                    std::string_view dir = lower_short(
                        sp == std::string_view::npos ? stmt : stmt.substr(0, sp), dbuf);
                    std::string_view arg =
                        (sp == std::string_view::npos) ? std::string_view{} : trim_ws(stmt.substr(sp));

                    if (dir == ".intel_syntax") {
                        intel_mode_ = true;
                    } else if (dir == ".att_syntax") {
                        intel_mode_ = false;
                    } else if (dir == ".text") {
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
                               dir == ".seh_pushreg" || dir == ".seh_stackalloc" ||
                               dir == ".seh_endprologue") {
                        mod.detected_os = TargetOs::Windows;
                        if (dir == ".def" && !arg.empty()) {
                            auto dsp = arg.find_first_of(" \t,;");
                            std::string_view dsym = (dsp == std::string_view::npos) ? arg : arg.substr(0, dsp);
                            if (is_valid_asm_symbol(dsym)) func_syms.insert(mod.intern(dsym));
                        }
                    } else if (dir == ".globl" || dir == ".global" || dir == ".private_extern") {
                        if (dir == ".private_extern") mod.detected_os = TargetOs::MacOS;
                        split_operands(arg, raw_ops);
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
                        split_operands(arg, raw_ops);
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

                bool has_lock = pending_lock_;
                pending_lock_ = false;
                bool has_rep = false;
                std::string_view rest = stmt;
                std::string_view raw_mn;

                while (!rest.empty()) {
                    auto sp = rest.find_first_of(" \t");
                    std::string_view tok = (sp == std::string_view::npos) ? rest : rest.substr(0, sp);
                    char tbuf[64];
                    std::string_view tok_lo = lower_short(tok, tbuf);
                    if (tok_lo == "lock") {
                        has_lock = true;
                        rest = (sp == std::string_view::npos) ? std::string_view{} : trim_ws(rest.substr(sp));
                        continue;
                    }
                    if (tok_lo == "rep" || tok_lo == "repz" || tok_lo == "repe") {
                        has_rep = true;
                        rest = (sp == std::string_view::npos) ? std::string_view{} : trim_ws(rest.substr(sp));
                        continue;
                    }
                    if (tok_lo == "bnd" || tok_lo == "notrack") {
                        rest = (sp == std::string_view::npos) ? std::string_view{} : trim_ws(rest.substr(sp));
                        continue;
                    }
                    raw_mn = tok;
                    rest = (sp == std::string_view::npos) ? std::string_view{} : trim_ws(rest.substr(sp));
                    break;
                }

                if (raw_mn.empty()) {
                    if (has_lock) pending_lock_ = true;
                    continue;
                }

                AsmInst inst;
                if (keep_raw) inst.raw_line = mod.intern(stmt);
                auto norm = normalize_x86_mnemonic(raw_mn, !intel_mode_, has_lock, has_rep, mod);
                inst.mnemonic = norm.mn;
                inst.normalized = norm.normalized;

                if (norm.force_nop) {
                    cur_fn.items.push_back(AsmItem{inst});
                    continue;
                }

                if (inst.mnemonic == "nop" && !rest.empty()) {
                    inst.normalized = true;
                    cur_fn.items.push_back(AsmItem{inst});
                    continue;
                }

                raw_ops.clear();
                if (!rest.empty()) split_operands(rest, raw_ops);
                bool branch = is_branch_mnemonic(inst.mnemonic);
                bool ok = true;
                std::string_view err;

                if (has_rep && inst.mnemonic != "ret" && inst.mnemonic != "pause") {
                    ok = false;
                    err = "rep string instruction unsupported";
                }
                if (ok && raw_ops.size() > SmallArray<AsmOperand, 4>::kCapacity) {
                    ok = false;
                    err = "too many operands";
                }

                if (ok) {
                    for (std::string_view rop : raw_ops) {
                        AsmOperand op;
                        bool parsed = intel_mode_
                                          ? parse_intel_operand(rop, branch, mod, pp.consts, op, err)
                                          : parse_att_operand(rop, branch, mod, pp.consts, mem_parts, op, err);
                        if (!parsed) {
                            ok = false;
                            break;
                        }
                        inst.ops.push_back(op);
                    }
                }

                if (ok && !intel_mode_) {
                    if (inst.ops.size() == 2) {
                        std::swap(inst.ops[0], inst.ops[1]);
                    } else if (inst.ops.size() == 3) {
                        std::swap(inst.ops[0], inst.ops[2]);
                    }
                }

                if (ok && norm.width != MemWidth::None) {
                    for (auto& op : inst.ops) {
                        if (auto* m = std::get_if<MemOp>(&op); m && m->width == MemWidth::None) {
                            m->width = norm.width;
                        }
                    }
                }

                if (ok && inst.ops.size() == 1 &&
                    (inst.mnemonic == "shl" || inst.mnemonic == "shr" || inst.mnemonic == "sar" ||
                     inst.mnemonic == "rol" || inst.mnemonic == "ror")) {
                    inst.ops.push_back(ImmOp{1, {}, false});
                    inst.normalized = true;
                }

                if (ok && has_lock && intel_mode_ && !inst.ops.empty()) {
                    MemWidth op_w = MemWidth::None;
                    if (const auto* m = std::get_if<MemOp>(&inst.ops[0]); m && m->width != MemWidth::None) {
                        op_w = m->width;
                    } else if (inst.ops.size() >= 2) {
                        if (const auto* r = std::get_if<RegOp>(&inst.ops[1])) {
                            if (auto pr = gen::x86_64::parse_reg(r->name)) {
                                uint16_t bits = gen::x86_64::reg_info(*pr).bits;
                                if (bits == 32) op_w = MemWidth::Dword;
                                else if (bits == 64) op_w = MemWidth::Qword;
                                else if (bits == 16) op_w = MemWidth::Word;
                                else if (bits == 8) op_w = MemWidth::Byte;
                            }
                        }
                    }
                    if (op_w == MemWidth::Dword) {
                        if (inst.mnemonic == "lock_add") inst.mnemonic = "lock_add32";
                        else if (inst.mnemonic == "lock_cmpxchg") inst.mnemonic = "lock_cmpxchg32";
                        else if (inst.mnemonic == "lock_xadd") inst.mnemonic = "lock_xadd32";
                    }
                }

                if (ok && inst.mnemonic == "xchg" && inst.ops.size() == 2) {
                    auto* r0 = std::get_if<RegOp>(&inst.ops[0]);
                    auto* r1 = std::get_if<RegOp>(&inst.ops[1]);
                    if (r0 && r1 && r0->name == r1->name) {
                        if (auto pr = gen::x86_64::parse_reg(r0->name)) {
                            const auto& info = gen::x86_64::reg_info(*pr);
                            if (info.bits != 32 || *pr == gen::x86_64::Reg::EAX) {
                                inst.mnemonic = "nop";
                                inst.ops.clear();
                                inst.normalized = true;
                            }
                        }
                    }
                }

                if (ok && inst.mnemonic == "mov" && inst.ops.size() == 2) {
                    bool has_xmm = false;
                    for (const auto& op : inst.ops) {
                        if (auto* r = std::get_if<RegOp>(&op)) {
                            if (r->name.starts_with("xmm")) has_xmm = true;
                        }
                    }
                    char mbuf[64];
                    if (has_xmm && (norm.width == MemWidth::Qword || lower_short(raw_mn, mbuf) == "movq")) {
                        inst.mnemonic = "movq";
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

private:
    bool intel_mode_ = false;
    bool pending_lock_ = false;
};

}  // namespace

std::unique_ptr<DialectParser> make_gas_x86_64_parser(bool intel_default) {
    return std::make_unique<GasX86_64Parser>(intel_default);
}

}  // namespace aw::asm2aw
