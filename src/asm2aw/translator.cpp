#include "asm2aw/preprocess.hpp"
#include "asm2aw/translator.hpp"

#include "aarch64_isa.hpp"
#include "aarch64_regs.hpp"
#include "core/bits.hpp"
#include "core/overloaded.hpp"
#include "token_table.hpp"
#include "x86_64_isa.hpp"
#include "x86_64_regs.hpp"

#include <algorithm>
#include <cassert>
#include <charconv>
#include <unordered_map>
#include <unordered_set>

namespace aw::asm2aw {

void append_i64(std::string& dst, int64_t v) {
    char buf[32];
    auto r = std::to_chars(buf, buf + sizeof(buf), v);
    dst.append(buf, static_cast<std::size_t>(r.ptr - buf));
}

void append_u64(std::string& dst, uint64_t v) {
    char buf[32];
    auto r = std::to_chars(buf, buf + sizeof(buf), v);
    dst.append(buf, static_cast<std::size_t>(r.ptr - buf));
}

void append_le_uint(std::vector<uint8_t>& out, uint64_t val, std::size_t width_bytes) {
    assert(width_bytes <= 8);
    if (width_bytes > 8) width_bytes = 8;
    for (std::size_t i = 0; i < width_bytes; ++i) {
        out.push_back(static_cast<uint8_t>((val >> (i * 8u)) & 0xFFu));
    }
}

void append_data_zeros(AsmDataItem& di, uint64_t count) noexcept {
    if (count == 0) return;
    uint64_t used = static_cast<uint64_t>(di.bytes.size());
    uint64_t cap = (used >= kMaxDataTotalBytes) ? 0u : (kMaxDataTotalBytes - used);
    if (di.zero_bytes >= cap) {
        di.zero_bytes = cap;
    } else if (count > cap - di.zero_bytes) {
        di.zero_bytes = cap;
    } else {
        di.zero_bytes += count;
    }
}

bool flush_data_zeros(AsmDataItem& di) {
    if (di.truncated) return false;
    if (di.zero_bytes == 0) return true;
    if (di.zero_bytes <= kMaxDataLiteralBytes &&
        di.bytes.size() <= kMaxDataLiteralBytes - static_cast<std::size_t>(di.zero_bytes)) {
        di.bytes.insert(di.bytes.end(), static_cast<std::size_t>(di.zero_bytes), 0u);
        di.zero_bytes = 0;
        return true;
    }
    di.truncated = true;
    return false;
}

void append_data_bytes(AsmDataItem& di, std::span<const uint8_t> data) {
    if (data.empty()) return;
    if (!flush_data_zeros(di) ||
        data.size() > kMaxDataLiteralBytes - di.bytes.size()) {
        di.truncated = true;
        append_data_zeros(di, static_cast<uint64_t>(data.size()));
        return;
    }
    di.bytes.insert(di.bytes.end(), data.begin(), data.end());
}

void append_data_le_uint(AsmDataItem& di, uint64_t val, std::size_t width_bytes) {
    if (width_bytes == 0) return;
    if (val == 0 && di.bytes.empty()) {
        append_data_zeros(di, static_cast<uint64_t>(width_bytes));
        return;
    }
    if (!flush_data_zeros(di) ||
        width_bytes > kMaxDataLiteralBytes - di.bytes.size()) {
        di.truncated = true;
        append_data_zeros(di, static_cast<uint64_t>(width_bytes));
        return;
    }
    if (width_bytes <= 8) {
        append_le_uint(di.bytes, val, width_bytes);
    } else {
        append_le_uint(di.bytes, val, 8);
        di.bytes.insert(di.bytes.end(), width_bytes - 8, 0u);
    }
}

bool parse_quoted_bytes(std::string_view lit, std::vector<uint8_t>& out) {
    lit = trim_ws(lit);
    if (lit.size() < 2) return false;
    char q = lit.front();
    if ((q != '"' && q != '\'') || lit.back() != q) return false;
    std::string_view body = lit.substr(1, lit.size() - 2);
    for (std::size_t i = 0; i < body.size(); ++i) {
        char c = body[i];
        if (q == '"' && c == '\\' && i + 1 < body.size()) {
            char n = body[++i];
            switch (n) {
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case '\\': out.push_back('\\'); break;
                case '"': out.push_back('"'); break;
                case '\'': out.push_back('\''); break;
                case 'x': {
                    auto hv = [](char ch) -> int {
                        if (ch >= '0' && ch <= '9') return ch - '0';
                        if (ch >= 'a' && ch <= 'f') return 10 + (ch - 'a');
                        if (ch >= 'A' && ch <= 'F') return 10 + (ch - 'A');
                        return -1;
                    };
                    uint8_t b = 0;
                    int digits = 0;
                    while (digits < 2 && i + 1 < body.size()) {
                        int d = hv(body[i + 1]);
                        if (d < 0) break;
                        b = static_cast<uint8_t>((b << 4) | static_cast<uint8_t>(d));
                        ++i;
                        ++digits;
                    }
                    out.push_back(b);
                    break;
                }
                default:
                    if (n >= '0' && n <= '7') {
                        uint8_t b = static_cast<uint8_t>(n - '0');
                        for (int k = 0; k < 2 && i + 1 < body.size() && body[i + 1] >= '0' && body[i + 1] <= '7'; ++k) {
                            b = static_cast<uint8_t>((b << 3) | static_cast<uint8_t>(body[++i] - '0'));
                        }
                        out.push_back(b);
                    } else {
                        out.push_back(static_cast<uint8_t>(n));
                    }
                    break;
            }
        } else {
            out.push_back(static_cast<uint8_t>(c));
        }
    }
    return true;
}

bool handle_gas_data_directive(std::string_view dir_lower, std::string_view arg,
                               std::size_t cur_data_idx, AsmModule& mod,
                               const StringMap<int64_t>& consts) {
    // `.comm sym, size[, align]` / `.lcomm sym, size[, align]` / `.zerofill __DATA,__bss,sym,size[,align]`
    auto split_csv = [](std::string_view s) {
        std::vector<std::string_view> out;
        int paren = 0;
        char quote = 0;
        std::size_t st = 0;
        for (std::size_t i = 0; i < s.size(); ++i) {
            char c = s[i];
            if (quote != 0) {
                if (c == '\\' && i + 1 < s.size()) ++i;
                else if (c == quote) quote = 0;
                continue;
            }
            if (c == '"' || c == '\'') quote = c;
            else if (c == '(') ++paren;
            else if (c == ')') { if (paren > 0) --paren; }
            else if (c == ',' && paren == 0) {
                out.push_back(trim_ws(s.substr(st, i - st)));
                st = i + 1;
            }
        }
        auto tail = trim_ws(s.substr(st));
        if (!tail.empty()) out.push_back(tail);
        return out;
    };

    if (dir_lower == ".comm" || dir_lower == ".lcomm") {
        auto parts = split_csv(arg);
        if (parts.size() >= 2 && is_valid_asm_symbol(parts[0])) {
            int64_t sz = 0;
            if (eval_const_expr(parts[1], consts, ExprSyntax::Gas, sz) && sz > 0) {
                AsmDataItem di;
                di.name = mod.intern(parts[0]);
                di.section = ".bss";
                di.is_mut = true;
                di.is_global = (dir_lower == ".comm");
                di.zero_bytes = static_cast<uint64_t>(sz);
                mod.data_items.push_back(std::move(di));
            }
        }
        return true;
    }
    if (dir_lower == ".zerofill") {
        mod.detected_os = TargetOs::MacOS;
        auto parts = split_csv(arg);
        if (parts.size() >= 4 && is_valid_asm_symbol(parts[2])) {
            int64_t sz = 0;
            if (eval_const_expr(parts[3], consts, ExprSyntax::Gas, sz) && sz > 0) {
                AsmDataItem di;
                di.name = mod.intern(parts[2]);
                di.section = ".bss";
                di.is_mut = true;
                di.zero_bytes = static_cast<uint64_t>(sz);
                mod.data_items.push_back(std::move(di));
            }
        }
        return true;
    }

    if (cur_data_idx >= mod.data_items.size()) return false;
    AsmDataItem& di = mod.data_items[cur_data_idx];

    std::size_t int_w = 0;
    if (dir_lower == ".byte") int_w = 1;
    else if (dir_lower == ".2byte" || dir_lower == ".short" || dir_lower == ".word" || dir_lower == ".hword") int_w = 2;
    else if (dir_lower == ".4byte" || dir_lower == ".long" || dir_lower == ".int") int_w = 4;
    else if (dir_lower == ".8byte" || dir_lower == ".quad" || dir_lower == ".xword") int_w = 8;

    if (int_w > 0) {
        auto parts = split_csv(arg);
        for (auto p : parts) {
            int64_t iv = 0;
            bool ok = parse_int_literal(p, iv) || eval_const_expr(p, consts, ExprSyntax::Gas, iv);
            append_data_le_uint(di, ok ? static_cast<uint64_t>(iv) : 0u, int_w);
        }
        return true;
    }

    if (dir_lower == ".ascii" || dir_lower == ".asciz" || dir_lower == ".string") {
        auto parts = split_csv(arg);
        std::vector<uint8_t> tmp;
        for (auto p : parts) {
            tmp.clear();
            if (parse_quoted_bytes(p, tmp)) {
                if (dir_lower != ".ascii") tmp.push_back(0u);
                append_data_bytes(di, tmp);
            }
        }
        return true;
    }

    if (dir_lower == ".zero" || dir_lower == ".space" || dir_lower == ".skip") {
        auto parts = split_csv(arg);
        if (!parts.empty()) {
            int64_t count = 0;
            int64_t fill = 0;
            if (eval_const_expr(parts[0], consts, ExprSyntax::Gas, count) && count > 0) {
                if (parts.size() >= 2) (void)eval_const_expr(parts[1], consts, ExprSyntax::Gas, fill);
                uint64_t ucnt = static_cast<uint64_t>(count);
                if (fill == 0) {
                    append_data_zeros(di, ucnt);
                } else if (flush_data_zeros(di) &&
                           ucnt <= kMaxDataLiteralBytes - di.bytes.size()) {
                    di.bytes.insert(di.bytes.end(), static_cast<std::size_t>(ucnt),
                                    static_cast<uint8_t>(fill & 0xFF));
                } else {
                    di.truncated = true;
                    append_data_zeros(di, ucnt);
                }
            }
        }
        return true;
    }

    if (dir_lower == ".fill") {
        auto parts = split_csv(arg);
        if (!parts.empty()) {
            int64_t rep = 0, sz = 1, val = 0;
            if (eval_const_expr(parts[0], consts, ExprSyntax::Gas, rep) && rep > 0) {
                if (parts.size() >= 2) (void)eval_const_expr(parts[1], consts, ExprSyntax::Gas, sz);
                if (parts.size() >= 3) (void)eval_const_expr(parts[2], consts, ExprSyntax::Gas, val);
                if (sz > 0 && sz <= 8) {
                    uint64_t urep = static_cast<uint64_t>(rep);
                    uint64_t usz = static_cast<uint64_t>(sz);
                    uint64_t total = (urep > kMaxDataTotalBytes / usz) ? kMaxDataTotalBytes : (urep * usz);
                    if (val == 0) {
                        append_data_zeros(di, total);
                    } else if (flush_data_zeros(di) &&
                               urep <= (kMaxDataLiteralBytes - di.bytes.size()) / usz) {
                        for (uint64_t k = 0; k < urep; ++k) {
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
    return false;
}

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
    } else if (s.size() >= 2 && s[0] == '0' && (s[1] == 'o' || s[1] == 'O')) {
        base = 8;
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
        out.insert(0, "sym_");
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
        case Dialect::NasmX86_64: return "nasm";
        case Dialect::MasmX86_64: return "masm";
        case Dialect::ArmAsm64: return "armasm64";
    }
    return "auto";
}

bool parse_dialect_name(std::string_view s, Dialect& out) noexcept {
    std::string lo = to_lower_ascii(s);
    if (lo == "auto") { out = Dialect::Auto; return true; }
    if (lo == "gas-att" || lo == "att" || lo == "x86_64-att") { out = Dialect::GasAttX86_64; return true; }
    if (lo == "gas-intel" || lo == "intel" || lo == "x86_64-intel") { out = Dialect::GasIntelX86_64; return true; }
    if (lo == "gas-aarch64" || lo == "aarch64" || lo == "arm64") { out = Dialect::GasAArch64; return true; }
    if (lo == "nasm" || lo == "yasm") { out = Dialect::NasmX86_64; return true; }
    if (lo == "masm" || lo == "ml64" || lo == "uasm") { out = Dialect::MasmX86_64; return true; }
    if (lo == "armasm64" || lo == "msvc-arm64") { out = Dialect::ArmAsm64; return true; }
    return false;
}

Dialect detect_dialect(std::string_view src) noexcept {
    // Sample first ~16 KB line-by-line (skipping pure comment lines and checking token boundaries)
    std::string_view sample = src.substr(0, std::min<std::size_t>(src.size(), 16384));
    int att_score = 0;
    int intel_score = 0;
    int arm_score = 0;
    int nasm_score = 0;
    int masm_score = 0;
    int armasm_score = 0;

    auto ieq = [](std::string_view a, std::string_view b) noexcept -> bool {
        if (a.size() != b.size()) return false;
        for (std::size_t i = 0; i < a.size(); ++i) {
            char ca = a[i];
            if (ca >= 'A' && ca <= 'Z') ca = static_cast<char>(ca - 'A' + 'a');
            if (ca != b[i]) return false;
        }
        return true;
    };

    std::size_t pos = 0;
    bool in_blk = false;
    while (pos < sample.size()) {
        std::size_t nl = sample.find('\n', pos);
        std::string_view line =
            (nl == std::string_view::npos) ? sample.substr(pos) : sample.substr(pos, nl - pos);
        pos = (nl == std::string_view::npos) ? sample.size() : nl + 1;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        line = trim_ws(line);
        if (line.empty()) continue;

        if (in_blk) {
            if (auto end = line.find("*/"); end != std::string_view::npos) {
                in_blk = false;
                line = trim_ws(line.substr(end + 2));
                if (line.empty()) continue;
            } else {
                continue;
            }
        }
        if (line.starts_with("/*")) {
            if (auto end = line.find("*/", 2); end != std::string_view::npos) {
                line = trim_ws(line.substr(end + 2));
                if (line.empty()) continue;
            } else {
                in_blk = true;
                continue;
            }
        }
        if (line.starts_with("//") || line.starts_with(";")) continue;

        // Strip trailing `//` and `;` for non-GAS-separator heuristics on this line
        std::string_view code = line;
        if (auto sl = code.find("//"); sl != std::string_view::npos) code = trim_ws(code.substr(0, sl));
        if (auto sc = code.find(';'); sc != std::string_view::npos && !code.starts_with(".def")) {
            code = trim_ws(code.substr(0, sc));
        }
        if (code.empty()) continue;

        std::size_t sp1 = code.find_first_of(" \t");
        std::string_view w0 = (sp1 == std::string_view::npos) ? code : code.substr(0, sp1);
        std::string_view rest1 = (sp1 == std::string_view::npos) ? std::string_view{} : trim_ws(code.substr(sp1 + 1));
        std::size_t sp2 = rest1.find_first_of(" \t");
        std::string_view w1 = (sp2 == std::string_view::npos) ? rest1 : rest1.substr(0, sp2);

        if (ieq(w0, ".intel_syntax")) return Dialect::GasIntelX86_64;

        // Line-level directive keywords (token-exact, never confused by `.section` vs `section`)
        if (ieq(w0, "default") && (ieq(w1, "rel") || ieq(w1, "abs"))) nasm_score += 5;
        else if (ieq(w0, "bits") && (w1 == "64" || w1 == "32")) nasm_score += 5;
        else if (ieq(w0, "use64") || ieq(w0, "%macro") || ieq(w0, "%imacro") ||
                 ieq(w0, "%define") || ieq(w0, "%idefine") || ieq(w0, "%assign") ||
                 ieq(w0, "%include") || ieq(w0, "%ifdef") || ieq(w0, "%ifndef") ||
                 ieq(w0, "%endif") || ieq(w0, "%rep")) nasm_score += 5;
        else if (ieq(w0, "section") || ieq(w0, "global")) nasm_score += 3;
        else if (ieq(w0, "times") || ieq(w0, "resb") || ieq(w0, "resq") ||
                 ieq(w1, "resb") || ieq(w1, "resq")) nasm_score += 3;

        if (ieq(w0, ".code") || ieq(w0, ".data?") || ieq(w0, ".endprolog") ||
            ieq(w0, "extrn") || ieq(w0, "includelib") || ieq(w0, "public") ||
            ieq(w1, "segment") || ieq(w1, "ends") || ieq(w1, "textequ")) {
            masm_score += 5;
        }
        if (ieq(w1, "proc") || ieq(w1, "endp") || ieq(w0, "endp")) {
            masm_score += 3;
        }

        if (ieq(w0, "area") || ieq(w0, "leaf_entry") || ieq(w0, "nested_entry") ||
            ieq(w0, "leaf_end") || ieq(w0, "nested_end") || ieq(w0, "prolog_end") ||
            ieq(w0, "export") || ieq(w0, "import") || ieq(w0, "ltorg") || ieq(w0, "mend") ||
            ieq(w0, "dcb") || ieq(w0, "dcd") || ieq(w0, "dcq") ||
            ieq(w1, "dcb") || ieq(w1, "dcd") || ieq(w1, "dcq")) {
            armasm_score += 5;
        }
        if (code.find("|.") != std::string_view::npos) armasm_score += 4;

        // Instruction / operand token heuristics on this non-comment line
        if (code.find("%rax") != std::string_view::npos || code.find("%rsp") != std::string_view::npos ||
            code.find("%rdi") != std::string_view::npos || code.find("%rbp") != std::string_view::npos ||
            code.find("%eax") != std::string_view::npos || code.find("%rsi") != std::string_view::npos ||
            code.find("(%r") != std::string_view::npos) {
            att_score += 2;
        }
        if (code.find("QWORD PTR") != std::string_view::npos || code.find("DWORD PTR") != std::string_view::npos ||
            code.find("qword ptr") != std::string_view::npos || code.find("dword ptr") != std::string_view::npos ||
            code.find("OFFSET FLAT:") != std::string_view::npos) {
            intel_score += 2;
        }
        if (ieq(w0, "mov") && (rest1.starts_with("rax,") || rest1.starts_with("rbp,"))) intel_score += 1;
        if (ieq(w0, "push") && ieq(w1, "rbp")) intel_score += 1;

        if (code.find("[rel ") != std::string_view::npos || code.find("wrt ..") != std::string_view::npos) {
            nasm_score += 4;
        }
        if (code.find("dup (") != std::string_view::npos || code.find("DUP (") != std::string_view::npos ||
            code.find("dup(") != std::string_view::npos || code.find("DUP(") != std::string_view::npos) {
            masm_score += 4;
        }

        if (ieq(w0, "stp") || ieq(w0, "ldp") || ieq(w0, "adrp") || ieq(w0, "cbz") || ieq(w0, "cbnz") ||
            code.find("x29, x30") != std::string_view::npos || code.find("x0, x1") != std::string_view::npos ||
            code.find(", #") != std::string_view::npos || code.find("[sp, #") != std::string_view::npos) {
            arm_score += 2;
        }
    }

    if (armasm_score >= 5 && armasm_score > att_score && armasm_score > intel_score &&
        armasm_score > nasm_score && (arm_score > 0 || armasm_score > masm_score)) {
        return Dialect::ArmAsm64;
    }
    if (masm_score >= 3 && masm_score >= nasm_score && masm_score > att_score && masm_score > arm_score) {
        return Dialect::MasmX86_64;
    }
    if (nasm_score >= 3 && nasm_score > att_score && nasm_score > arm_score) return Dialect::NasmX86_64;
    if (arm_score > att_score && arm_score > intel_score) return Dialect::GasAArch64;
    if (intel_score > att_score) return Dialect::GasIntelX86_64;
    return Dialect::GasAttX86_64;
}

namespace {

// Validate x86_64 instruction operand compatibility against asmwise's ISA table.
bool validate_x86_64_inst(const AsmInst& inst, std::string_view& reason) noexcept {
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
        reason = "mnemonic not in x86_64 ISA table";
        return false;
    }

    auto op_matches = [](gen::x86_64::OpClass cls, const AsmOperand& op) noexcept -> bool {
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

    reason = "operand combination not supported by x86_64 ISA table";
    return false;
}

// Validate AArch64 instruction operand compatibility against asmwise's ISA table & range limits.
bool validate_aarch64_inst(const AsmInst& inst, std::string_view& reason) noexcept {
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
                    reason = "unsupported pre/post-indexed memory operand on aarch64";
                    return false;
                }
            }
        }
    }
    auto descs = gen::aarch64::lookup_mnemonic(lookup_mn);
    if (descs.empty()) {
        reason = "mnemonic not in aarch64 ISA table";
        return false;
    }

    auto op_matches = [](gen::aarch64::OpClass cls, const AsmOperand& op) noexcept -> bool {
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
            int64_t off = m.post_index ? m.post_imm : m.disp;
            if ((off & 7) != 0 || !fits_signed<7>(off / 8)) continue;
        }
        return true;
    }

    reason = "operand combination/range not supported by aarch64 ISA table";
    return false;
}

// Resolve GAS numeric local labels (1:, 1f, 1b) and MASM anonymous labels (@@:, @F, @B)
// within each function into unique `.Lnum_<n>_<idx>` names.
void resolve_numeric_labels(AsmFunc& fn, AsmModule& mod) {
    bool any_numeric = false;
    for (const auto& item : fn.items) {
        if (const auto* lbl = std::get_if<AsmLabel>(&item.kind); lbl && lbl->is_numeric) {
            any_numeric = true;
            break;
        }
        if (const auto* inst = std::get_if<AsmInst>(&item.kind)) {
            for (const auto& op : inst->ops) {
                if (const auto* lop = std::get_if<LabelOp>(&op);
                    lop && (lop->is_num_fwd || lop->is_num_bwd)) {
                    any_numeric = true;
                    break;
                }
            }
            if (any_numeric) break;
        }
    }
    if (!any_numeric) return;

    std::unordered_map<uint32_t, std::vector<std::pair<std::size_t, std::string_view>>> defs;
    std::unordered_map<uint32_t, uint32_t> counters;
    std::string scratch;

    for (std::size_t i = 0; i < fn.items.size(); ++i) {
        if (auto* lbl = std::get_if<AsmLabel>(&fn.items[i].kind); lbl && lbl->is_numeric) {
            uint32_t seq = ++counters[lbl->num_id];
            scratch.assign(".Lnum_");
            append_u64(scratch, lbl->num_id);
            scratch.push_back('_');
            append_u64(scratch, seq);
            lbl->name = mod.intern(scratch);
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
            std::string_view resolved{};
            if (lop->is_num_fwd) {
                auto ub = std::upper_bound(
                    vec.begin(), vec.end(), i,
                    [](std::size_t cur, const auto& entry) { return cur < entry.first; });
                if (ub != vec.end()) resolved = ub->second;
            } else {
                auto lb = std::lower_bound(
                    vec.begin(), vec.end(), i,
                    [](const auto& entry, std::size_t cur) { return entry.first < cur; });
                if (lb != vec.begin()) resolved = std::prev(lb)->second;
            }
            if (resolved.empty()) {
                inst->supported = false;
                inst->skip_reason = "unresolved numeric local label direction";
            } else {
                lop->name = resolved;
                lop->is_local = true;
                lop->is_num_fwd = false;
                lop->is_num_bwd = false;
            }
        }
    }
}

void append_x86_mem(std::string& out, const MemOp& m) {
    switch (m.width) {
        case MemWidth::Byte: out.append("byte "); break;
        case MemWidth::Word: out.append("word "); break;
        case MemWidth::Dword: out.append("dword "); break;
        case MemWidth::Qword: out.append("qword "); break;
        case MemWidth::None: break;
    }
    out.push_back('[');
    bool has_term = false;
    auto append_term = [&](std::string_view t) {
        if (has_term) out.append(" + ");
        out.append(t);
        has_term = true;
    };

    if (m.rip_rel) {
        append_term("rip");
        if (!m.symbol.empty()) append_term(m.symbol);
    } else {
        if (!m.base.empty()) append_term(m.base);
        if (!m.index.empty()) {
            if (has_term) out.append(" + ");
            out.append(m.index);
            if (m.scale > 1) {
                out.push_back('*');
                append_u64(out, m.scale);
            }
            has_term = true;
        }
    }
    if (m.disp != 0 || !has_term) {
        if (!has_term) {
            append_i64(out, m.disp);
        } else if (m.disp > 0) {
            out.append(" + ");
            append_i64(out, m.disp);
        } else {
            out.append(" - ");
            append_u64(out, 0u - static_cast<uint64_t>(m.disp));
        }
    }
    out.push_back(']');
}

void append_arm_mem(std::string& out, const MemOp& m) {
    out.push_back('[');
    out.append(m.base);
    if (m.pre_index) {
        out.append(", #");
        append_i64(out, m.disp);
        out.append("]!");
    } else if (m.post_index) {
        out.append("], #");
        append_i64(out, m.post_imm);
    } else if (m.disp != 0) {
        out.append(", #");
        append_i64(out, m.disp);
        out.push_back(']');
    } else {
        out.push_back(']');
    }
}

void append_escaped_bytes_lit(std::string& out, const std::vector<uint8_t>& bytes) {
    static constexpr char kHex[] = "0123456789abcdef";
    out.push_back('"');
    for (uint8_t b : bytes) {
        if (b == '\\') {
            out.append("\\\\");
        } else if (b == '"') {
            out.append("\\\"");
        } else if (b == '\n') {
            out.append("\\n");
        } else if (b == '\r') {
            out.append("\\r");
        } else if (b == '\t') {
            out.append("\\t");
        } else if (b == 0) {
            out.append("\\0");
        } else if (b >= 0x20 && b <= 0x7E) {
            out.push_back(static_cast<char>(b));
        } else {
            out.append("\\x");
            out.push_back(kHex[(b >> 4) & 0xFu]);
            out.push_back(kHex[b & 0xFu]);
        }
    }
    out.push_back('"');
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
        Arch file_arch = (dialect == Dialect::GasAArch64 || dialect == Dialect::ArmAsm64)
                             ? Arch::AArch64
                             : Arch::X86_64;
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
            case Dialect::NasmX86_64:
                parser = make_nasm_x86_64_parser();
                break;
            case Dialect::MasmX86_64:
                parser = make_masm_x86_64_parser();
                break;
            case Dialect::ArmAsm64:
                parser = make_armasm64_parser();
                break;
            default:
                res.ok = false;
                res.error = std::string("dialect '") + std::string(dialect_name(dialect)) +
                            "' parser not yet registered";
                return res;
        }
        parser->parse(src, mod, opts, res.stats, res.warnings);
    }

    // Deduplicate and sanitize function names
    std::unordered_map<std::string_view, std::string_view> fn_name_map;
    std::unordered_set<std::string_view> used_top_names;
    fn_name_map.reserve(mod.functions.size() * 2 + 16);
    used_top_names.reserve((mod.functions.size() + mod.data_items.size()) * 2 + 32);

    for (auto& fn : mod.functions) {
        std::string base = sanitize_ident(fn.name);
        std::string unique = base;
        uint32_t suffix = 1;
        while (used_top_names.contains(unique)) {
            unique = base;
            unique.push_back('_');
            append_u64(unique, ++suffix);
        }
        std::string_view interned = mod.intern(unique);
        used_top_names.insert(interned);
        fn_name_map[fn.name] = interned;
        fn.name = interned;
    }

    // Deduplicate and sanitize real translated data items (skip empty 0-byte items)
    std::unordered_map<std::string_view, std::string_view> data_sym_map;
    data_sym_map.reserve(mod.data_items.size() * 2 + 32);
    {
        std::size_t write_idx = 0;
        for (std::size_t ri = 0; ri < mod.data_items.size(); ++ri) {
            auto& di = mod.data_items[ri];
            if (di.bytes.empty() && di.zero_bytes == 0) continue;
            if (write_idx != ri) mod.data_items[write_idx] = std::move(di);
            ++write_idx;
        }
        mod.data_items.resize(write_idx);
    }
    for (auto& di : mod.data_items) {
        if (auto it = data_sym_map.find(di.name); it != data_sym_map.end()) {
            di.bytes.clear();
            di.zero_bytes = 0;
            continue;
        }
        std::string base = sanitize_ident(di.name);
        std::string unique = base;
        uint32_t k = 1;
        while (used_top_names.contains(unique)) {
            unique.assign("dat_");
            unique.append(base);
            if (k > 1) {
                unique.push_back('_');
                append_u64(unique, k);
            }
            ++k;
        }
        std::string_view interned = mod.intern(unique);
        used_top_names.insert(interned);
        data_sym_map[di.name] = interned;
        di.name = interned;
    }

    // Resolve numeric labels & collect local labels per function, then validate all instructions
    std::unordered_set<std::string_view> extern_fns;
    std::unordered_set<std::string_view> static_stubs;

    auto register_data_sym = [&](std::string_view raw) -> std::string_view {
        if (auto it = data_sym_map.find(raw); it != data_sym_map.end()) return it->second;
        // Taking the address of a defined function (e.g. `lea rax, [rip + fn]`, `OFFSET fn`, `adrp x0, fn`)
        if (auto fit = fn_name_map.find(raw); fit != fn_name_map.end()) return fit->second;
        std::string base = sanitize_ident(raw);
        std::string s = base;
        uint32_t k = 1;
        while (used_top_names.contains(s)) {
            s.assign("dat_");
            s.append(base);
            if (k > 1) {
                s.push_back('_');
                append_u64(s, k);
            }
            ++k;
        }
        std::string_view interned = mod.intern(s);
        used_top_names.insert(interned);
        data_sym_map[raw] = interned;
        static_stubs.insert(interned);
        return interned;
    };

    auto register_extern_fn = [&](std::string_view raw) -> std::string_view {
        if (auto it = fn_name_map.find(raw); it != fn_name_map.end()) return it->second;
        std::string base = sanitize_ident(raw);
        std::string s = base;
        uint32_t k = 1;
        while (used_top_names.contains(s)) {
            s.assign("ext_");
            s.append(base);
            s.push_back('_');
            append_u64(s, ++k);
        }
        std::string_view interned = mod.intern(s);
        used_top_names.insert(interned);
        fn_name_map[raw] = interned;
        extern_fns.insert(interned);
        return interned;
    };

    std::unordered_map<std::string_view, std::string_view> lmap;
    std::unordered_set<std::string_view> used_locals;

    for (auto& fn : mod.functions) {
        resolve_numeric_labels(fn, mod);

        lmap.clear();
        used_locals.clear();
        for (auto& item : fn.items) {
            if (auto* lbl = std::get_if<AsmLabel>(&item.kind)) {
                std::string san = sanitize_local_label(lbl->name);
                std::string uniq = san;
                uint32_t k = 1;
                while (used_locals.contains(uniq)) {
                    uniq = san;
                    uniq.push_back('_');
                    append_u64(uniq, ++k);
                }
                std::string_view interned = mod.intern(uniq);
                used_locals.insert(interned);
                lmap[lbl->name] = interned;
                lbl->name = interned;
            }
        }

        // Validate every instruction and collect external / static symbol references
        for (auto& item : fn.items) {
            auto* inst = std::get_if<AsmInst>(&item.kind);
            if (!inst) continue;

            std::string_view reason;
            bool valid = (mod.arch == Arch::X86_64)
                             ? validate_x86_64_inst(*inst, reason)
                             : validate_aarch64_inst(*inst, reason);
            if (!valid) {
                inst->supported = false;
                inst->skip_reason = reason;
                if (opts.strict) {
                    res.ok = false;
                    res.error = "unsupported instruction '";
                    res.error.append(inst->raw_line);
                    res.error.append("': ");
                    res.error.append(inst->skip_reason);
                    return res;
                }
                ++res.stats.insts_skipped;
                continue;
            }

            bool op_ok = true;
            for (auto& op : inst->ops) {
                if (auto* lop = std::get_if<LabelOp>(&op)) {
                    if (auto it = lmap.find(lop->name); it != lmap.end()) {
                        lop->name = it->second;
                        lop->is_local = true;
                    } else if (inst->mnemonic == "adrp" || inst->mnemonic == "adr") {
                        lop->name = register_data_sym(lop->name);
                        lop->is_local = false;
                    } else if (lop->is_local) {
                        op_ok = false;
                        inst->skip_reason = "unresolved local label";
                        break;
                    } else {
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
                    res.error = "unsupported instruction '";
                    res.error.append(inst->raw_line);
                    res.error.append("': ");
                    res.error.append(inst->skip_reason);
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
        if (mod.arch == Arch::AArch64) {
            if (mod.detected_os == TargetOs::MacOS) abi = gen::AbiKind::apple_arm64;
            else if (mod.detected_os == TargetOs::Windows) abi = gen::AbiKind::win_arm64;
            else abi = gen::AbiKind::aapcs64;
        } else {
            if (mod.detected_os == TargetOs::Windows) abi = gen::AbiKind::win64;
            else abi = gen::AbiKind::sysv64;
        }
    }
    std::string_view abi_str = gen::abi_desc(abi).name;

    // Emit .aw output directly into a single pre-reserved buffer (zero std::format overhead!)
    std::string& out = res.aw_source;
    out.reserve(total_src_bytes + 4096);

    if (opts.preserve_comments) {
        out.append("// Generated by asm2aw (dialect: ");
        out.append(dialect_name(mod.detected_dialect));
        out.append(", arch: ");
        out.append(mod.arch == Arch::AArch64 ? "aarch64" : "x86_64");
        out.append(")\n");
        if (!opts.source_name.empty()) {
            out.append("// Source: ");
            for (char c : opts.source_name) {
                out.push_back((c == '\n' || c == '\r') ? ' ' : c);
            }
            out.push_back('\n');
        }
        out.push_back('\n');
    }

    // Emit external function declarations (sorted for determinism)
    std::vector<std::string_view> sorted_externs(extern_fns.begin(), extern_fns.end());
    std::sort(sorted_externs.begin(), sorted_externs.end());
    for (std::string_view ef : sorted_externs) {
        out.append("extern fn ");
        out.append(ef);
        out.append("() abi(");
        out.append(abi_str);
        out.append(")\n");
    }
    if (!sorted_externs.empty()) out.push_back('\n');

    // Emit real translated data items
    for (const auto& di : mod.data_items) {
        uint64_t bsz = static_cast<uint64_t>(di.bytes.size());
        uint64_t total_sz = (di.zero_bytes > kMaxDataTotalBytes - std::min(bsz, kMaxDataTotalBytes))
                                ? kMaxDataTotalBytes
                                : (bsz + di.zero_bytes);
        if (total_sz == 0) continue;
        ++res.stats.data_items_emitted;
        if (di.is_global) out.append("pub ");
        out.append(di.is_mut ? "static mut " : "static ");
        out.append(di.name);
        out.append(": [u8 : ");
        append_u64(out, total_sz);
        out.append("]");
        if (!di.section.empty()) {
            out.append(" section(\"");
            out.append(di.section);
            out.append("\")");
        }
        out.append(" = ");
        if (di.truncated || di.bytes.empty() || di.bytes.size() > kMaxDataLiteralBytes) {
            out.append("{ ..zero }\n");
        } else {
            append_escaped_bytes_lit(out, di.bytes);
            out.push_back('\n');
        }
    }
    if (res.stats.data_items_emitted > 0) out.push_back('\n');

    // Emit static symbol stubs for unresolved external data symbols (sorted for determinism)
    std::vector<std::string_view> sorted_statics(static_stubs.begin(), static_stubs.end());
    std::sort(sorted_statics.begin(), sorted_statics.end());
    for (std::string_view st : sorted_statics) {
        out.append("static ");
        out.append(st);
        out.append(": u64 = 0\n");
    }
    if (!sorted_statics.empty()) out.push_back('\n');

    // Emit functions
    for (const auto& fn : mod.functions) {
        ++res.stats.functions_emitted;
        if (fn.is_global) out.append("pub ");
        out.append("fn ");
        out.append(fn.name);
        out.append("() abi(");
        out.append(abi_str);
        out.append(") unchecked(all) {\n");

        for (const auto& item : fn.items) {
            if (const auto* lbl = std::get_if<AsmLabel>(&item.kind)) {
                out.append(lbl->name);
                out.append(":\n");
                continue;
            }
            const auto& inst = std::get<AsmInst>(item.kind);
            if (!inst.supported) {
                if (opts.preserve_comments) {
                    out.append("    // [asm2aw skipped: ");
                    out.append(inst.skip_reason);
                    out.append("] ");
                    out.append(inst.raw_line);
                    out.push_back('\n');
                }
                continue;
            }

            out.append("    ");
            out.append(inst.mnemonic);
            for (std::size_t i = 0; i < inst.ops.size(); ++i) {
                out.append(i == 0 ? " " : ", ");
                const auto& op = inst.ops[i];
                match(
                    op,
                    [&](const RegOp& r) { out.append(r.name); },
                    [&](const ImmOp& im) {
                        if (!im.symbol.empty()) {
                            out.push_back('&');
                            out.append(im.symbol);
                        } else if (mod.arch == Arch::AArch64) {
                            out.push_back('#');
                            append_i64(out, im.value);
                        } else {
                            append_i64(out, im.value);
                        }
                    },
                    [&](const LabelOp& l) { out.append(l.name); },
                    [&](const MemOp& m) {
                        if (mod.arch == Arch::AArch64) {
                            append_arm_mem(out, m);
                        } else {
                            append_x86_mem(out, m);
                        }
                    },
                    [&](const ShiftOp& sh) {
                        out.append(sh.kind);
                        out.append(" #");
                        append_i64(out, sh.amount);
                    });
            }
            out.push_back('\n');
        }

        out.append("}\n\n");
    }

    return res;
}

}  // namespace aw::asm2aw
