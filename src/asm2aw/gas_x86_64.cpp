#include "asm2aw/translator.hpp"

#include "x86_64_isa.hpp"
#include "x86_64_regs.hpp"

#include <algorithm>
#include <cctype>
#include <unordered_set>

namespace aw::asm2aw {

namespace {

bool is_digit(char c) noexcept { return c >= '0' && c <= '9'; }

// Strip block comments /* ... */ across lines, tracking state.
std::string strip_line_comments(std::string_view line, bool& in_block_comment, bool intel_mode) {
    std::string out;
    out.reserve(line.size());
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
            out.push_back(c);
            if (c == '\\' && i + 1 < line.size()) {
                out.push_back(line[++i]);
            } else if (c == '"') {
                in_str = false;
            }
            continue;
        }
        if (c == '"') {
            in_str = true;
            out.push_back(c);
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
        // In Intel syntax (e.g., NASM-like or clang intel), '#' is comment; ';' separates statements in GAS.
        (void)intel_mode;
        out.push_back(c);
    }
    return out;
}

// Split statement line on ';' outside quotes.
std::vector<std::string_view> split_statements(std::string_view s) {
    std::vector<std::string_view> parts;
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
    return parts;
}

// Split operands on ',' outside (...) and [...] and quotes.
std::vector<std::string_view> split_operands(std::string_view s) {
    std::vector<std::string_view> out;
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
    return out;
}

std::string_view strip_sym_modifier(std::string_view s) noexcept {
    // Strip @PLT, @GOTPCREL, @GOTPCREL(%rip) handled separately, etc.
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

bool is_x86_gpr64(std::string_view r) noexcept {
    auto pr = gen::x86_64::parse_reg(r);
    if (!pr.has_value()) return false;
    const auto& info = gen::x86_64::reg_info(*pr);
    return info.bank == gen::x86_64::RegBank::Gpr && info.bits == 64;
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

// Parse a single AT&T operand into AsmOperand.
bool parse_att_operand(std::string_view raw, bool is_branch_target, AsmOperand& out,
                       std::string& err) {
    raw = trim_ws(raw);
    if (raw.empty()) {
        err = "empty operand";
        return false;
    }

    // Indirect branch/call target `*op`
    bool indirect_star = false;
    if (raw.front() == '*') {
        indirect_star = true;
        raw = trim_ws(raw.substr(1));
        if (raw.empty()) {
            err = "empty indirect operand";
            return false;
        }
    }

    // Segment override e.g. %fs:0x28 — unsupported in asmwise encoder
    if (raw.find(':') != std::string_view::npos) {
        err = "segment override unsupported";
        return false;
    }

    // Register: %rax
    if (raw.front() == '%') {
        std::string r = to_lower_ascii(raw.substr(1));
        if (!gen::x86_64::parse_reg(r).has_value()) {
            err = "unsupported register '" + r + "'";
            return false;
        }
        out = RegOp{std::move(r)};
        return true;
    }

    // Immediate: $expr
    if (raw.front() == '$') {
        auto imm_s = trim_ws(raw.substr(1));
        int64_t val = 0;
        if (parse_int_literal(imm_s, val)) {
            out = ImmOp{val, {}, false};
            return true;
        }
        // Symbolic immediate like `$sym`
        auto sym = strip_sym_modifier(imm_s);
        if (is_valid_asm_symbol(sym)) {
            out = ImmOp{0, std::string(sym), false};
            return true;
        }
        err = "unsupported immediate expression";
        return false;
    }

    // Memory operand: disp(base, index, scale)
    auto lparen = raw.find('(');
    if (lparen != std::string_view::npos) {
        auto rparen = raw.rfind(')');
        if (rparen == std::string_view::npos || rparen < lparen) {
            err = "malformed memory operand";
            return false;
        }
        MemOp mem;
        auto disp_part = trim_ws(raw.substr(0, lparen));
        if (!disp_part.empty()) {
            int64_t d = 0;
            if (parse_int_literal(disp_part, d)) {
                mem.disp = d;
            } else {
                // Could be `sym+off` or `sym` or `sym@GOTPCREL`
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
                    if (is_valid_asm_symbol(sym) &&
                        parse_int_literal(trim_ws(disp_part.substr(plus + 1)), off)) {
                        mem.symbol = std::string(sym);
                        mem.disp = off;
                    } else {
                        err = "complex symbolic displacement";
                        return false;
                    }
                } else if (minus != std::string_view::npos) {
                    int64_t off = 0;
                    auto sym = strip_sym_modifier(trim_ws(disp_part.substr(0, minus)));
                    if (is_valid_asm_symbol(sym) &&
                        parse_int_literal(trim_ws(disp_part.substr(minus)), off)) {
                        mem.symbol = std::string(sym);
                        mem.disp = off;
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
                    mem.symbol = std::string(sym);
                }
            }
        }

        if (!trim_ws(raw.substr(rparen + 1)).empty()) {
            err = "trailing tokens after ')'";
            return false;
        }
        auto inner = raw.substr(lparen + 1, rparen - lparen - 1);
        auto parts = split_operands(inner);
        if (parts.size() > 3) {
            err = "too many parts in memory operand";
            return false;
        }
        if (parts.size() >= 1 && !parts[0].empty()) {
            auto b = trim_ws(parts[0]);
            if (b.front() == '%') b = b.substr(1);
            std::string bl = to_lower_ascii(b);
            if (bl == "rip") {
                mem.rip_rel = true;
            } else {
                if (!is_x86_gpr64(bl)) {
                    err = "unsupported base register '" + bl + "'";
                    return false;
                }
                mem.base = std::move(bl);
            }
        }
        if (parts.size() >= 2 && !parts[1].empty()) {
            auto ix = trim_ws(parts[1]);
            if (ix.front() == '%') ix = ix.substr(1);
            std::string il = to_lower_ascii(ix);
            if (!is_x86_gpr64(il) || il == "rsp") {
                err = "unsupported index register '" + il + "'";
                return false;
            }
            mem.index = std::move(il);
        }
        if (parts.size() >= 3 && !parts[2].empty()) {
            int64_t sc = 1;
            if (!parse_int_literal(parts[2], sc) || (sc != 1 && sc != 2 && sc != 4 && sc != 8)) {
                err = "unsupported SIB scale";
                return false;
            }
            mem.scale = static_cast<uint8_t>(sc);
        }
        out = std::move(mem);
        return true;
    }

    // Branch/call target label or numeric label ref (1f / 1b)
    if (is_branch_target && !indirect_star) {
        uint32_t num = 0;
        bool is_fwd = false;
        if (is_numeric_label_ref(raw, num, is_fwd)) {
            LabelOp lop;
            lop.is_local = true;
            lop.is_num_fwd = is_fwd;
            lop.is_num_bwd = !is_fwd;
            lop.num_label = num;
            out = std::move(lop);
            return true;
        }
        auto sym = strip_sym_modifier(raw);
        if (!is_valid_asm_symbol(sym)) {
            err = "invalid branch target symbol";
            return false;
        }
        LabelOp lop;
        lop.name = std::string(sym);
        lop.is_local = (sym.front() == '.');
        out = std::move(lop);
        return true;
    }

    // Bare absolute displacement/symbol in AT&T is memory access — treat symbolic as rip-rel/mem or error
    int64_t abs_val = 0;
    if (parse_int_literal(raw, abs_val)) {
        MemOp mem;
        mem.disp = abs_val;
        out = std::move(mem);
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
    mem.symbol = std::string(sym);
    mem.rip_rel = true;
    out = std::move(mem);
    return true;
}

// Parse a single Intel operand into AsmOperand.
bool parse_intel_operand(std::string_view raw, bool is_branch_target, AsmOperand& out,
                         std::string& err) {
    raw = trim_ws(raw);
    if (raw.empty()) {
        err = "empty operand";
        return false;
    }
    if (raw.find(':') != std::string_view::npos) {
        // Handle `OFFSET FLAT:sym`
        std::string lo = to_lower_ascii(raw);
        auto pos = lo.find("offset flat:");
        if (pos != std::string::npos) {
            auto sym = strip_sym_modifier(trim_ws(raw.substr(pos + 12)));
            if (!is_valid_asm_symbol(sym)) {
                err = "invalid symbol in OFFSET FLAT";
                return false;
            }
            out = ImmOp{0, std::string(sym), false};
            return true;
        }
        err = "segment/modifier prefix unsupported";
        return false;
    }

    // Width prefix: BYTE/WORD/DWORD/QWORD [PTR] [...]
    MemWidth width = MemWidth::None;
    std::string_view rest = raw;
    {
        auto sp = rest.find_first_of(" \t");
        if (sp != std::string_view::npos) {
            std::string first = to_lower_ascii(rest.substr(0, sp));
            if (first == "byte") { width = MemWidth::Byte; rest = trim_ws(rest.substr(sp)); }
            else if (first == "word") { width = MemWidth::Word; rest = trim_ws(rest.substr(sp)); }
            else if (first == "dword") { width = MemWidth::Dword; rest = trim_ws(rest.substr(sp)); }
            else if (first == "qword") { width = MemWidth::Qword; rest = trim_ws(rest.substr(sp)); }
            else if (first == "xmmword" || first == "oword" || first == "ymmword" || first == "zmmword" ||
                     first == "tbyte") {
                err = "unsupported vector/extended memory width";
                return false;
            }
            if (width != MemWidth::None) {
                auto sp2 = rest.find_first_of(" \t[");
                if (sp2 != std::string_view::npos && to_lower_ascii(rest.substr(0, sp2)) == "ptr") {
                    rest = trim_ws(rest.substr(sp2));
                }
            }
        }
    }

    // Strip optional `OFFSET sym`
    {
        auto sp = rest.find_first_of(" \t");
        if (sp != std::string_view::npos && to_lower_ascii(rest.substr(0, sp)) == "offset") {
            auto sym = strip_sym_modifier(trim_ws(rest.substr(sp)));
            out = ImmOp{0, std::string(sym), false};
            return true;
        }
    }

    // Memory operand `[ ... ]`
    if (!rest.empty() && rest.front() == '[') {
        auto rb = rest.rfind(']');
        if (rb == std::string_view::npos) {
            err = "unclosed '['";
            return false;
        }
        if (!trim_ws(rest.substr(rb + 1)).empty()) {
            err = "trailing tokens after ']'";
            return false;
        }
        auto inner = trim_ws(rest.substr(1, rb - 1));
        MemOp mem;
        mem.width = width;
        uint64_t disp_u = 0;

        // Parse additive terms separated by '+' or '-'
        std::size_t i = 0;
        int64_t sign = 1;
        while (i < inner.size()) {
            while (i < inner.size() && (inner[i] == ' ' || inner[i] == '\t')) ++i;
            if (i >= inner.size()) break;
            if (inner[i] == '+') { ++i; continue; }
            if (inner[i] == '-') { sign = -sign; ++i; continue; }

            std::size_t start = i;
            while (i < inner.size() && inner[i] != '+' && inner[i] != '-') ++i;
            auto term = trim_ws(inner.substr(start, i - start));
            if (term.empty()) continue;

            if (term.find("@GOT") != std::string_view::npos ||
                term.find("@TLS") != std::string_view::npos) {
                err = "GOT/TLS relocation unsupported";
                return false;
            }

            // Check `reg*scale` or `scale*reg`
            auto star = term.find('*');
            if (star != std::string_view::npos) {
                auto lhs = trim_ws(term.substr(0, star));
                auto rhs = trim_ws(term.substr(star + 1));
                int64_t sc = 1;
                std::string reg_s;
                if (parse_int_literal(rhs, sc)) {
                    reg_s = to_lower_ascii(lhs);
                } else if (parse_int_literal(lhs, sc)) {
                    reg_s = to_lower_ascii(rhs);
                } else {
                    err = "unsupported scaled term";
                    return false;
                }
                if (sign < 0 || (sc != 1 && sc != 2 && sc != 4 && sc != 8) ||
                    !is_x86_gpr64(reg_s) || reg_s == "rsp") {
                    err = "unsupported index/scale";
                    return false;
                }
                if (!mem.index.empty()) {
                    err = "duplicate index register";
                    return false;
                }
                mem.index = std::move(reg_s);
                mem.scale = static_cast<uint8_t>(sc);
                sign = 1;
                continue;
            }

            // Integer displacement (wrap-safe unsigned accumulation)
            int64_t iv = 0;
            if (parse_int_literal(term, iv)) {
                uint64_t uiv = static_cast<uint64_t>(iv);
                disp_u = (sign < 0) ? (disp_u - uiv) : (disp_u + uiv);
                sign = 1;
                continue;
            }

            // Register?
            std::string lo = to_lower_ascii(term);
            if (lo == "rip") {
                mem.rip_rel = true;
                sign = 1;
                continue;
            }
            if (is_x86_gpr64(lo)) {
                if (sign < 0) {
                    err = "negative register term unsupported";
                    return false;
                }
                if (mem.base.empty()) {
                    mem.base = std::move(lo);
                } else if (mem.index.empty()) {
                    if (lo == "rsp") {
                        // `[rax + rsp]` -> swap so rsp is base and rax is index
                        if (mem.base == "rsp") {
                            err = "rsp cannot be SIB index";
                            return false;
                        }
                        mem.index = std::move(mem.base);
                        mem.base = "rsp";
                        mem.scale = 1;
                    } else {
                        mem.index = std::move(lo);
                        mem.scale = 1;
                    }
                } else {
                    err = "too many registers in memory operand";
                    return false;
                }
                sign = 1;
                continue;
            }
            if (gen::x86_64::parse_reg(lo).has_value()) {
                err = "non-64-bit address register '" + lo + "' unsupported";
                return false;
            }

            // Symbol in `[rip + sym]` or `[sym + reg]`
            auto sym = strip_sym_modifier(term);
            if (sign < 0 || !mem.symbol.empty() || !is_valid_asm_symbol(sym)) {
                err = "unsupported symbolic address expression";
                return false;
            }
            mem.symbol = std::string(sym);
            sign = 1;
        }
        mem.disp = static_cast<int64_t>(disp_u);

        out = std::move(mem);
        return true;
    }

    // Immediate integer?
    int64_t iv = 0;
    if (parse_int_literal(rest, iv)) {
        out = ImmOp{iv, {}, false};
        return true;
    }

    // Register?
    std::string lo = to_lower_ascii(rest);
    if (gen::x86_64::parse_reg(lo).has_value()) {
        out = RegOp{std::move(lo)};
        return true;
    }

    // Branch target / label / numeric label ref
    if (is_branch_target) {
        uint32_t num = 0;
        bool is_fwd = false;
        if (is_numeric_label_ref(rest, num, is_fwd)) {
            LabelOp lop;
            lop.is_local = true;
            lop.is_num_fwd = is_fwd;
            lop.is_num_bwd = !is_fwd;
            lop.num_label = num;
            out = std::move(lop);
            return true;
        }
        auto sym = strip_sym_modifier(rest);
        if (!is_valid_asm_symbol(sym)) {
            err = "invalid branch target symbol";
            return false;
        }
        LabelOp lop;
        lop.name = std::string(sym);
        lop.is_local = (sym.front() == '.');
        out = std::move(lop);
        return true;
    }

    // Symbolic immediate
    auto sym = strip_sym_modifier(rest);
    if (!is_valid_asm_symbol(sym)) {
        err = "unsupported operand '" + std::string(rest) + "'";
        return false;
    }
    out = ImmOp{0, std::string(sym), false};
    return true;
}

// Normalize AT&T or Intel x86-64 mnemonic + width hint.
struct NormalizedMn {
    std::string mn;
    MemWidth width = MemWidth::None;
    bool normalized = false;
    bool force_nop = false;
};

NormalizedMn normalize_x86_mnemonic(std::string_view raw_mn, bool att_mode, bool has_lock,
                                    bool has_rep) {
    std::string m = to_lower_ascii(raw_mn);
    NormalizedMn res{m, MemWidth::None, false, false};

    if (has_rep && (m == "ret" || m == "retq")) {
        res.mn = "ret";
        res.normalized = true;
        return res;
    }
    if (has_rep && (m == "nop" || m == "pause")) {
        res.mn = "pause";
        res.normalized = true;
        return res;
    }
    if (has_lock) {
        if (m == "addq") { res.mn = "lock_add"; res.width = MemWidth::Qword; res.normalized = true; return res; }
        if (m == "addl") { res.mn = "lock_add32"; res.width = MemWidth::Dword; res.normalized = true; return res; }
        if (m == "add") { res.mn = "lock_add"; res.normalized = true; return res; }
        if (m == "subq") { res.mn = "lock_sub"; res.width = MemWidth::Qword; res.normalized = true; return res; }
        if (m == "sub") { res.mn = "lock_sub"; res.normalized = true; return res; }
        if (m == "cmpxchgq") { res.mn = "lock_cmpxchg"; res.width = MemWidth::Qword; res.normalized = true; return res; }
        if (m == "cmpxchgl") { res.mn = "lock_cmpxchg32"; res.width = MemWidth::Dword; res.normalized = true; return res; }
        if (m == "cmpxchg") { res.mn = "lock_cmpxchg"; res.normalized = true; return res; }
        if (m == "xaddq") { res.mn = "lock_xadd"; res.width = MemWidth::Qword; res.normalized = true; return res; }
        if (m == "xaddl") { res.mn = "lock_xadd32"; res.width = MemWidth::Dword; res.normalized = true; return res; }
        if (m == "xadd") { res.mn = "lock_xadd"; res.normalized = true; return res; }
        res.mn = "lock_" + m;
        res.normalized = true;
        return res;
    }

    // Exact special aliases
    if (m == "retq") { res.mn = "ret"; res.normalized = true; return res; }
    if (m == "callq") { res.mn = "call"; res.normalized = true; return res; }
    if (m == "jmpq") { res.mn = "jmp"; res.normalized = true; return res; }
    if (m == "leaveq") { res.mn = "leave"; res.normalized = true; return res; }
    if (m == "cqto") { res.mn = "cqo"; res.normalized = true; return res; }
    if (m == "cltd") { res.mn = "cdq"; res.normalized = true; return res; }
    if (m == "movabsq" || m == "movabs") { res.mn = "mov"; res.width = MemWidth::Qword; res.normalized = true; return res; }
    if (m == "movzbq" || m == "movzbl" || m == "movzbw") {
        res.mn = "movzx"; res.width = MemWidth::Byte; res.normalized = true; return res;
    }
    if (m == "movzwq" || m == "movzwl") {
        res.mn = "movzx"; res.width = MemWidth::Word; res.normalized = true; return res;
    }
    if (m == "movsbq" || m == "movsbl" || m == "movsbw") {
        res.mn = "movsx"; res.width = MemWidth::Byte; res.normalized = true; return res;
    }
    if (m == "movswq" || m == "movswl") {
        res.mn = "movsx"; res.width = MemWidth::Word; res.normalized = true; return res;
    }
    if (m == "movslq") {
        res.mn = "movsxd"; res.width = MemWidth::Dword; res.normalized = true; return res;
    }
    if (m == "nopl" || m == "nopw" || m == "nopq") {
        res.mn = "nop"; res.normalized = true; res.force_nop = true; return res;
    }
    if (m == "sal" || m == "salq" || m == "sall" || m == "salw" || m == "salb") {
        res.mn = "shl";
        if (m.size() == 4) {
            if (m[3] == 'q') res.width = MemWidth::Qword;
            else if (m[3] == 'l') res.width = MemWidth::Dword;
            else if (m[3] == 'w') res.width = MemWidth::Word;
            else if (m[3] == 'b') res.width = MemWidth::Byte;
        }
        res.normalized = true;
        return res;
    }

    // Condition aliases
    if (m == "jnb") { res.mn = "jae"; res.normalized = true; return res; }
    if (m == "jnae") { res.mn = "jb"; res.normalized = true; return res; }
    if (m == "jna") { res.mn = "jbe"; res.normalized = true; return res; }
    if (m == "jnbe") { res.mn = "ja"; res.normalized = true; return res; }
    if (m == "jnge") { res.mn = "jl"; res.normalized = true; return res; }
    if (m == "jnl") { res.mn = "jge"; res.normalized = true; return res; }
    if (m == "jng") { res.mn = "jle"; res.normalized = true; return res; }
    if (m == "jnle") { res.mn = "jg"; res.normalized = true; return res; }
    if (m == "setz") { res.mn = "sete"; res.normalized = true; return res; }
    if (m == "setnz") { res.mn = "setne"; res.normalized = true; return res; }
    if (m == "cmovz" || m == "cmoveq") { res.mn = "cmove"; res.normalized = true; return res; }
    if (m == "cmovnz" || m == "cmovneq") { res.mn = "cmovne"; res.normalized = true; return res; }

    // AT&T `movq` is GPR/mem 64-bit mov (reverted to `movq` later if an XMM operand is present).
    if (att_mode && m == "movq") {
        res.mn = "mov";
        res.width = MemWidth::Qword;
        res.normalized = true;
        return res;
    }

    // If already directly in x86_64 ISA table, keep as-is!
    if (!gen::x86_64::lookup_mnemonic(m).empty()) {
        return res;
    }

    // In AT&T (or occasionally mixed) syntax, strip trailing b/w/l/q size suffix if base is in ISA table
    if (att_mode && m.size() >= 3) {
        char last = m.back();
        MemWidth w = MemWidth::None;
        if (last == 'q') w = MemWidth::Qword;
        else if (last == 'l') w = MemWidth::Dword;
        else if (last == 'w') w = MemWidth::Word;
        else if (last == 'b') w = MemWidth::Byte;
        if (w != MemWidth::None) {
            std::string base = m.substr(0, m.size() - 1);
            if (!gen::x86_64::lookup_mnemonic(base).empty()) {
                res.mn = std::move(base);
                res.width = w;
                res.normalized = true;
                return res;
            }
        }
    }

    return res;
}

class GasX86_64Parser final : public DialectParser {
public:
    explicit GasX86_64Parser(bool intel_default) : intel_mode_(intel_default) {}

    void parse(std::string_view src, AsmModule& mod, TranslateStats& stats,
               std::vector<std::string>& warnings) override {
        mod.arch = Arch::X86_64;
        mod.detected_dialect = intel_mode_ ? Dialect::GasIntelX86_64 : Dialect::GasAttX86_64;

        std::unordered_set<std::string> globals;
        std::unordered_set<std::string> func_syms;
        bool in_text = true;
        bool in_block_comment = false;
        AsmFunc* cur_fn = nullptr;

        auto ensure_fn = [&](std::string name, bool is_glob) {
            AsmFunc fn;
            fn.name = std::move(name);
            fn.is_global = is_glob || globals.contains(fn.name);
            mod.functions.push_back(std::move(fn));
            cur_fn = &mod.functions.back();
        };

        std::size_t pos = 0;
        while (pos < src.size()) {
            std::size_t nl = src.find('\n', pos);
            std::string_view raw_line =
                (nl == std::string_view::npos) ? src.substr(pos) : src.substr(pos, nl - pos);
            pos = (nl == std::string_view::npos) ? src.size() : nl + 1;
            ++stats.lines_read;

            if (!raw_line.empty() && raw_line.back() == '\r') raw_line.remove_suffix(1);
            std::string cleaned = strip_line_comments(raw_line, in_block_comment, intel_mode_);
            auto stmts = split_statements(cleaned);

            for (std::string_view stmt : stmts) {
                stmt = trim_ws(stmt);
                if (stmt.empty()) continue;

                // Handle one or more leading labels (`foo:` or `.L1:` or `1:`)
                while (!stmt.empty()) {
                    // Find label colon (before any whitespace/quote)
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
                        if (!lbl.empty() && lbl.front() != '.' && !is_all_digits(lbl)) {
                            mod.data_symbols.push_back(std::string(lbl));
                        }
                        continue;
                    }

                    if (is_all_digits(lbl)) {
                        uint32_t num_id = 0;
                        if (parse_u32_strict(lbl, num_id)) {
                            if (!cur_fn) ensure_fn("_asm_entry", false);
                            AsmLabel al;
                            al.is_numeric = true;
                            al.num_id = num_id;
                            cur_fn->items.push_back(AsmItem{std::move(al)});
                            ++stats.labels_emitted;
                        }
                    } else if (lbl.front() == '.' || (lbl.size() >= 2 && lbl[0] == 'L' &&
                                                      (lbl[1] == 'B' || lbl[1] == '_' || is_digit(lbl[1])))) {
                        if (!cur_fn) ensure_fn("_asm_entry", false);
                        AsmLabel al;
                        al.name = std::string(lbl);
                        cur_fn->items.push_back(AsmItem{std::move(al)});
                        ++stats.labels_emitted;
                    } else {
                        // Top-level label in .text: start a new function if global/typed or no current fn,
                        // or if it doesn't look like an internal jump label inside a hand-written routine.
                        bool start_new = (!cur_fn) || globals.contains(std::string(lbl)) ||
                                         func_syms.contains(std::string(lbl));
                        if (start_new) {
                            ensure_fn(std::string(lbl), globals.contains(std::string(lbl)));
                        } else {
                            // Treat non-global non-typed label inside an existing function as a local label
                            // (common in hand-written musl/assembly routines where internal entry/jump labels lack leading '.')
                            AsmLabel al;
                            al.name = std::string(lbl);
                            cur_fn->items.push_back(AsmItem{std::move(al)});
                            ++stats.labels_emitted;
                        }
                    }
                }

                if (stmt.empty()) continue;

                // Assembler directives
                if (stmt.front() == '.') {
                    auto sp = stmt.find_first_of(" \t");
                    std::string dir = to_lower_ascii(sp == std::string_view::npos ? stmt : stmt.substr(0, sp));
                    std::string_view arg = (sp == std::string_view::npos) ? std::string_view{} : trim_ws(stmt.substr(sp));

                    if (dir == ".intel_syntax") {
                        intel_mode_ = true;
                    } else if (dir == ".att_syntax") {
                        intel_mode_ = false;
                    } else if (dir == ".text") {
                        in_text = true;
                    } else if (dir == ".data" || dir == ".rodata" || dir == ".bss") {
                        in_text = false;
                    } else if (dir == ".section") {
                        std::string arg_lo = to_lower_ascii(arg);
                        in_text = (arg_lo.find(".text") != std::string::npos ||
                                   arg_lo.find("__text") != std::string::npos);
                    } else if (dir == ".globl" || dir == ".global") {
                        for (auto sym : split_operands(arg)) {
                            sym = trim_ws(sym);
                            if (!sym.empty()) {
                                globals.insert(std::string(sym));
                                for (auto& f : mod.functions) {
                                    if (f.name == sym) f.is_global = true;
                                }
                            }
                        }
                    } else if (dir == ".type") {
                        auto parts = split_operands(arg);
                        if (parts.size() >= 2 && to_lower_ascii(parts[1]).find("function") != std::string::npos) {
                            func_syms.insert(std::string(parts[0]));
                        }
                    }
                    ++stats.directives_skipped;
                    continue;
                }

                if (!in_text) continue;
                if (!cur_fn) ensure_fn("_asm_entry", false);

                // Parse instruction: optional prefix (`lock`, `rep`, `repz`, `repne`, `data16`, `bnd`, `notrack`) + mnemonic + operands
                bool has_lock = pending_lock_;
                pending_lock_ = false;
                bool has_rep = false;
                std::string_view rest = stmt;
                std::string_view raw_mn;

                while (!rest.empty()) {
                    auto sp = rest.find_first_of(" \t");
                    std::string_view tok = (sp == std::string_view::npos) ? rest : rest.substr(0, sp);
                    std::string tok_lo = to_lower_ascii(tok);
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
                inst.raw_line = std::string(stmt);
                auto norm = normalize_x86_mnemonic(raw_mn, !intel_mode_, has_lock, has_rep);
                inst.mnemonic = std::move(norm.mn);
                inst.normalized = norm.normalized;

                if (norm.force_nop) {
                    // Multi-byte nopl/nopw encodings normalize cleanly to 1-byte `nop`
                    inst.ops.clear();
                    cur_fn->items.push_back(AsmItem{std::move(inst)});
                    continue;
                }

                // Multi-byte `nop ...` in Intel syntax (e.g., `nop DWORD PTR [rax + 0]`)
                if (inst.mnemonic == "nop" && !rest.empty()) {
                    inst.ops.clear();
                    inst.normalized = true;
                    cur_fn->items.push_back(AsmItem{std::move(inst)});
                    continue;
                }

                auto raw_ops = rest.empty() ? std::vector<std::string_view>{} : split_operands(rest);
                bool branch = is_branch_mnemonic(inst.mnemonic);
                bool ok = true;
                std::string err;

                // GAS `rep movsb`/`rep stosb` etc. (not `rep ret`)
                if (has_rep && inst.mnemonic != "ret" && inst.mnemonic != "pause") {
                    ok = false;
                    err = "rep string instruction unsupported";
                }

                if (ok) {
                    inst.ops.reserve(raw_ops.size());
                    for (std::string_view rop : raw_ops) {
                        AsmOperand op;
                        bool parsed = intel_mode_
                                          ? parse_intel_operand(rop, branch, op, err)
                                          : parse_att_operand(rop, branch, op, err);
                        if (!parsed) {
                            ok = false;
                            break;
                        }
                        inst.ops.push_back(std::move(op));
                    }
                }

                // AT&T operand order is `src, dst` (or `imm, src, dst` for 3-op imul) -> reverse to Intel `dst, src`!
                if (ok && !intel_mode_) {
                    if (inst.ops.size() == 2) {
                        std::swap(inst.ops[0], inst.ops[1]);
                    } else if (inst.ops.size() == 3) {
                        // AT&T `imul $imm, src, dst` -> Intel `imul dst, src, imm`
                        std::swap(inst.ops[0], inst.ops[2]);
                    }
                }

                // Apply width hint from AT&T suffix to memory operand if missing
                if (ok && norm.width != MemWidth::None) {
                    for (auto& op : inst.ops) {
                        if (auto* m = std::get_if<MemOp>(&op); m && m->width == MemWidth::None) {
                            m->width = norm.width;
                        }
                    }
                }

                // AT&T 1-op shift `shlq %rax` means `shl rax, 1`
                if (ok && inst.ops.size() == 1 &&
                    (inst.mnemonic == "shl" || inst.mnemonic == "shr" || inst.mnemonic == "sar" ||
                     inst.mnemonic == "rol" || inst.mnemonic == "ror")) {
                    inst.ops.push_back(ImmOp{1, {}, false});
                    inst.normalized = true;
                }

                // In Intel mode, dispatch 32-bit vs 64-bit `lock_add` / `lock_cmpxchg` / `lock_xadd` from operand width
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

                // `xchg ax, ax` / `xchg eax, eax` / `xchg rax, rax` (non-32-bit except eax) -> `nop`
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

                // `movq xmm, r64` / `movq r64, xmm`: ensure `movq` stays `movq` when xmm is involved
                if (ok && inst.mnemonic == "mov" && inst.ops.size() == 2) {
                    bool has_xmm = false;
                    for (const auto& op : inst.ops) {
                        if (auto* r = std::get_if<RegOp>(&op)) {
                            if (r->name.starts_with("xmm")) has_xmm = true;
                        }
                    }
                    if (has_xmm && (norm.width == MemWidth::Qword || to_lower_ascii(raw_mn) == "movq")) {
                        inst.mnemonic = "movq";
                    }
                }

                if (!ok) {
                    inst.supported = false;
                    inst.skip_reason = std::move(err);
                }

                cur_fn->items.push_back(AsmItem{std::move(inst)});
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
