#include "asm2aw/preprocess.hpp"
#include "asm2aw/translator.hpp"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <vector>

namespace aw::asm2aw {

namespace {

constexpr uint32_t kMaxExpansionDepth = 32;
constexpr uint32_t kMaxIncludeDepth = 16;
constexpr uint32_t kMaxOutputLines = 250000;
constexpr uint32_t kMaxRepeatCount = 16384;
constexpr std::size_t kMaxOutputBytes = 64u * 1024u * 1024u;
constexpr std::size_t kMaxExpandedLineBytes = 512u * 1024u;
constexpr uint64_t kMaxPreprocessSteps = 1000000;

inline bool is_ident_start_ch(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '.';
}

inline bool is_ident_cont_ch(char c) noexcept {
    return is_ident_start_ch(c) || (c >= '0' && c <= '9') || c == '$';
}

// Macro parameter identifier chars: excludes `.` (ARM `$param.` concat / MASM `p.field`) and `$`
inline bool is_macro_param_start_ch(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

inline bool is_macro_param_cont_ch(char c) noexcept {
    return is_macro_param_start_ch(c) || (c >= '0' && c <= '9');
}

inline bool is_hex_ch(char c) noexcept {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

inline int hex_digit(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

inline bool iequals(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        char ca = a[i];
        char cb = b[i];
        if (ca >= 'A' && ca <= 'Z') ca = static_cast<char>(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = static_cast<char>(cb - 'A' + 'a');
        if (ca != cb) return false;
    }
    return true;
}

// Stack-allocated lowercase helper for hot-path transparent StringMap lookups (zero heap allocs)
inline std::string_view lower_stack(std::string_view s, char (&buf)[128]) noexcept {
    if (s.size() > 128) return {};
    for (std::size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        buf[i] = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
    }
    return std::string_view{buf, s.size()};
}

// Lookup constant with zero-alloc optional case-insensitive fallback for MASM/armasm64
bool lookup_const(const StringMap<int64_t>& consts, std::string_view name, bool ci,
                  int64_t& out) noexcept {
    if (auto it = consts.find(name); it != consts.end()) {
        out = it->second;
        return true;
    }
    if (ci) {
        char buf[128];
        if (auto lo = lower_stack(name, buf); !lo.empty()) {
            if (auto it = consts.find(lo); it != consts.end()) {
                out = it->second;
                return true;
            }
        } else {
            std::string lo_str = to_lower_ascii(name);
            if (auto it = consts.find(lo_str); it != consts.end()) {
                out = it->second;
                return true;
            }
        }
    }
    return false;
}

// ============================================================================
// Constant Expression Evaluator (recursive descent, wrap-safe unsigned math)
// ============================================================================
class ConstExprParser {
public:
    ConstExprParser(std::string_view src, const StringMap<int64_t>& consts, ExprSyntax syntax)
        : src_(src), consts_(consts), syntax_(syntax),
          case_insensitive_(syntax == ExprSyntax::Masm || syntax == ExprSyntax::ArmAsm) {}

    bool parse(int64_t& out) noexcept {
        skip_ws();
        if (pos_ >= src_.size()) return false;
        uint64_t v = 0;
        if (!parse_lor(v)) return false;
        skip_ws();
        if (pos_ != src_.size()) return false;
        out = static_cast<int64_t>(v);
        return true;
    }

private:
    void skip_ws() noexcept {
        while (pos_ < src_.size() &&
               (src_[pos_] == ' ' || src_[pos_] == '\t' || src_[pos_] == '\r')) {
            ++pos_;
        }
    }

    bool match_str(std::string_view tok) noexcept {
        skip_ws();
        if (src_.substr(pos_).starts_with(tok)) {
            pos_ += tok.size();
            return true;
        }
        return false;
    }

    bool match_kw(std::string_view kw) noexcept {
        skip_ws();
        if (pos_ + kw.size() > src_.size()) return false;
        if (!iequals(src_.substr(pos_, kw.size()), kw)) return false;
        if (pos_ + kw.size() < src_.size() && is_ident_cont_ch(src_[pos_ + kw.size()])) {
            return false;
        }
        pos_ += kw.size();
        return true;
    }

    bool parse_lor(uint64_t& out) noexcept {
        if (!parse_land(out)) return false;
        while (true) {
            if (match_str("||") || match_kw(":LOR:")) {
                uint64_t rhs = 0;
                bool prev_no_eval = no_eval_;
                if (out != 0) no_eval_ = true;
                bool ok = parse_land(rhs);
                no_eval_ = prev_no_eval;
                if (!ok) return false;
                out = (out != 0 || rhs != 0) ? 1u : 0u;
            } else {
                break;
            }
        }
        return true;
    }

    bool parse_land(uint64_t& out) noexcept {
        if (!parse_bitor(out)) return false;
        while (true) {
            if (match_str("&&") || match_kw(":LAND:")) {
                uint64_t rhs = 0;
                bool prev_no_eval = no_eval_;
                if (out == 0) no_eval_ = true;
                bool ok = parse_bitor(rhs);
                no_eval_ = prev_no_eval;
                if (!ok) return false;
                out = (out != 0 && rhs != 0) ? 1u : 0u;
            } else {
                break;
            }
        }
        return true;
    }

    bool parse_bitor(uint64_t& out) noexcept {
        if (!parse_bitxor(out)) return false;
        while (true) {
            skip_ws();
            if (pos_ < src_.size() && src_[pos_] == '|' &&
                (pos_ + 1 >= src_.size() || src_[pos_ + 1] != '|')) {
                ++pos_;
                uint64_t rhs = 0;
                if (!parse_bitxor(rhs)) return false;
                out |= rhs;
            } else if (match_kw("or") || match_kw(":OR:")) {
                uint64_t rhs = 0;
                if (!parse_bitxor(rhs)) return false;
                out |= rhs;
            } else {
                break;
            }
        }
        return true;
    }

    bool parse_bitxor(uint64_t& out) noexcept {
        if (!parse_bitand(out)) return false;
        while (true) {
            skip_ws();
            if (pos_ < src_.size() && src_[pos_] == '^') {
                ++pos_;
                uint64_t rhs = 0;
                if (!parse_bitand(rhs)) return false;
                out ^= rhs;
            } else if (match_kw("xor") || match_kw(":EOR:")) {
                uint64_t rhs = 0;
                if (!parse_bitand(rhs)) return false;
                out ^= rhs;
            } else {
                break;
            }
        }
        return true;
    }

    bool parse_bitand(uint64_t& out) noexcept {
        if (!parse_eq(out)) return false;
        while (true) {
            skip_ws();
            if (pos_ < src_.size() && src_[pos_] == '&' &&
                (pos_ + 1 >= src_.size() || src_[pos_ + 1] != '&') &&
                !(syntax_ == ExprSyntax::ArmAsm && pos_ + 1 < src_.size() && is_hex_ch(src_[pos_ + 1]))) {
                ++pos_;
                uint64_t rhs = 0;
                if (!parse_eq(rhs)) return false;
                out &= rhs;
            } else if (match_kw("and") || match_kw(":AND:")) {
                uint64_t rhs = 0;
                if (!parse_eq(rhs)) return false;
                out &= rhs;
            } else {
                break;
            }
        }
        return true;
    }

    bool parse_eq(uint64_t& out) noexcept {
        if (!parse_rel(out)) return false;
        while (true) {
            if (match_str("==")) {
                uint64_t rhs = 0;
                if (!parse_rel(rhs)) return false;
                out = (out == rhs) ? 1u : 0u;
            } else if (match_str("!=") || match_str("<>")) {
                uint64_t rhs = 0;
                if (!parse_rel(rhs)) return false;
                out = (out != rhs) ? 1u : 0u;
            } else {
                skip_ws();
                if (pos_ < src_.size() && src_[pos_] == '=' &&
                    (pos_ + 1 >= src_.size() || src_[pos_ + 1] != '=')) {
                    ++pos_;
                    uint64_t rhs = 0;
                    if (!parse_rel(rhs)) return false;
                    out = (out == rhs) ? 1u : 0u;
                } else if (match_kw("eq")) {
                    uint64_t rhs = 0;
                    if (!parse_rel(rhs)) return false;
                    out = (out == rhs) ? 1u : 0u;
                } else if (match_kw("ne")) {
                    uint64_t rhs = 0;
                    if (!parse_rel(rhs)) return false;
                    out = (out != rhs) ? 1u : 0u;
                } else {
                    break;
                }
            }
        }
        return true;
    }

    bool parse_rel(uint64_t& out) noexcept {
        if (!parse_shift(out)) return false;
        while (true) {
            if (match_str("<=")) {
                uint64_t rhs = 0;
                if (!parse_shift(rhs)) return false;
                out = (static_cast<int64_t>(out) <= static_cast<int64_t>(rhs)) ? 1u : 0u;
            } else if (match_str(">=")) {
                uint64_t rhs = 0;
                if (!parse_shift(rhs)) return false;
                out = (static_cast<int64_t>(out) >= static_cast<int64_t>(rhs)) ? 1u : 0u;
            } else {
                skip_ws();
                if (pos_ < src_.size() && src_[pos_] == '<' &&
                    (pos_ + 1 >= src_.size() || (src_[pos_ + 1] != '<' && src_[pos_ + 1] != '>' && src_[pos_ + 1] != '='))) {
                    ++pos_;
                    uint64_t rhs = 0;
                    if (!parse_shift(rhs)) return false;
                    out = (static_cast<int64_t>(out) < static_cast<int64_t>(rhs)) ? 1u : 0u;
                } else if (pos_ < src_.size() && src_[pos_] == '>' &&
                           (pos_ + 1 >= src_.size() || (src_[pos_ + 1] != '>' && src_[pos_ + 1] != '='))) {
                    ++pos_;
                    uint64_t rhs = 0;
                    if (!parse_shift(rhs)) return false;
                    out = (static_cast<int64_t>(out) > static_cast<int64_t>(rhs)) ? 1u : 0u;
                } else if (match_kw("lt")) {
                    uint64_t rhs = 0;
                    if (!parse_shift(rhs)) return false;
                    out = (static_cast<int64_t>(out) < static_cast<int64_t>(rhs)) ? 1u : 0u;
                } else if (match_kw("le")) {
                    uint64_t rhs = 0;
                    if (!parse_shift(rhs)) return false;
                    out = (static_cast<int64_t>(out) <= static_cast<int64_t>(rhs)) ? 1u : 0u;
                } else if (match_kw("gt")) {
                    uint64_t rhs = 0;
                    if (!parse_shift(rhs)) return false;
                    out = (static_cast<int64_t>(out) > static_cast<int64_t>(rhs)) ? 1u : 0u;
                } else if (match_kw("ge")) {
                    uint64_t rhs = 0;
                    if (!parse_shift(rhs)) return false;
                    out = (static_cast<int64_t>(out) >= static_cast<int64_t>(rhs)) ? 1u : 0u;
                } else {
                    break;
                }
            }
        }
        return true;
    }

    bool parse_shift(uint64_t& out) noexcept {
        if (!parse_add(out)) return false;
        while (true) {
            if (match_str("<<") || match_kw("shl") || match_kw(":SHL:")) {
                uint64_t rhs = 0;
                if (!parse_add(rhs)) return false;
                out = (rhs >= 64u) ? 0u : (out << rhs);
            } else if (match_str(">>") || match_kw("shr") || match_kw(":SHR:")) {
                uint64_t rhs = 0;
                if (!parse_add(rhs)) return false;
                int64_t sl = static_cast<int64_t>(out);
                if (rhs >= 64u) out = (sl < 0) ? ~uint64_t{0} : 0u;
                else out = static_cast<uint64_t>(sl >> rhs);
            } else {
                break;
            }
        }
        return true;
    }

    bool parse_add(uint64_t& out) noexcept {
        if (!parse_mul(out)) return false;
        while (true) {
            skip_ws();
            if (pos_ < src_.size() && src_[pos_] == '+') {
                ++pos_;
                uint64_t rhs = 0;
                if (!parse_mul(rhs)) return false;
                out += rhs;
            } else if (pos_ < src_.size() && src_[pos_] == '-') {
                ++pos_;
                uint64_t rhs = 0;
                if (!parse_mul(rhs)) return false;
                out -= rhs;
            } else {
                break;
            }
        }
        return true;
    }

    bool parse_mul(uint64_t& out) noexcept {
        if (!parse_unary(out)) return false;
        while (true) {
            skip_ws();
            if (pos_ < src_.size() && src_[pos_] == '*') {
                ++pos_;
                uint64_t rhs = 0;
                if (!parse_unary(rhs)) return false;
                out *= rhs;
            } else if (pos_ < src_.size() && src_[pos_] == '/') {
                ++pos_;
                if (pos_ < src_.size() && src_[pos_] == '/') ++pos_;  // NASM signed `//`
                uint64_t rhs = 0;
                if (!parse_unary(rhs)) return false;
                int64_t sr = static_cast<int64_t>(rhs);
                int64_t sl = static_cast<int64_t>(out);
                if (sr == 0) {
                    if (no_eval_) { out = 0; continue; }
                    return false;
                }
                if (sl == INT64_MIN && sr == -1) out = static_cast<uint64_t>(INT64_MIN);
                else out = static_cast<uint64_t>(sl / sr);
            } else if ((pos_ < src_.size() && src_[pos_] == '%') || match_kw("mod") || match_kw(":MOD:")) {
                if (pos_ < src_.size() && src_[pos_] == '%') {
                    ++pos_;
                    if (pos_ < src_.size() && src_[pos_] == '%') ++pos_;  // NASM `%%`
                }
                uint64_t rhs = 0;
                if (!parse_unary(rhs)) return false;
                int64_t sr = static_cast<int64_t>(rhs);
                int64_t sl = static_cast<int64_t>(out);
                if (sr == 0) {
                    if (no_eval_) { out = 0; continue; }
                    return false;
                }
                if (sl == INT64_MIN && sr == -1) out = 0u;
                else out = static_cast<uint64_t>(sl % sr);
            } else {
                break;
            }
        }
        return true;
    }

    bool parse_unary(uint64_t& out) noexcept {
        if (depth_ >= 64) return false;
        ++depth_;
        bool ok = parse_unary_inner(out);
        --depth_;
        return ok;
    }

    bool parse_unary_inner(uint64_t& out) noexcept {
        skip_ws();
        if (pos_ >= src_.size()) return false;
        char c = src_[pos_];
        if (c == '+') { ++pos_; return parse_unary(out); }
        if (c == '-') {
            ++pos_;
            if (!parse_unary(out)) return false;
            out = 0u - out;
            return true;
        }
        if (c == '~') {
            ++pos_;
            if (!parse_unary(out)) return false;
            out = ~out;
            return true;
        }
        if (c == '!') {
            ++pos_;
            if (!parse_unary(out)) return false;
            out = (out == 0) ? 1u : 0u;
            return true;
        }
        if (match_kw("not") || match_kw(":NOT:")) {
            if (!parse_unary(out)) return false;
            out = ~out;
            return true;
        }
        if (match_kw(":LNOT:")) {
            if (!parse_unary(out)) return false;
            out = (out == 0) ? 1u : 0u;
            return true;
        }
        return parse_primary(out);
    }

    bool parse_primary(uint64_t& out) noexcept {
        skip_ws();
        if (pos_ >= src_.size()) return false;

        // Parenthesized sub-expression
        if (src_[pos_] == '(') {
            ++pos_;
            if (!parse_lor(out)) return false;
            skip_ws();
            if (pos_ >= src_.size() || src_[pos_] != ')') return false;
            ++pos_;
            return true;
        }

        // Character literal `'A'` or `'ABCD'` (up to 8 bytes little-endian)
        if (src_[pos_] == '\'') {
            ++pos_;
            uint64_t v = 0;
            unsigned shift = 0;
            bool any = false;
            while (pos_ < src_.size() && src_[pos_] != '\'') {
                unsigned char ch = static_cast<unsigned char>(src_[pos_++]);
                if (ch == '\\' && pos_ < src_.size()) {
                    char esc = src_[pos_++];
                    switch (esc) {
                        case 'n': ch = '\n'; break;
                        case 'r': ch = '\r'; break;
                        case 't': ch = '\t'; break;
                        case '0': ch = '\0'; break;
                        case '\\': ch = '\\'; break;
                        case '\'': ch = '\''; break;
                        default: ch = static_cast<unsigned char>(esc); break;
                    }
                }
                if (shift < 64) {
                    v |= (uint64_t{ch} << shift);
                    shift += 8;
                }
                any = true;
            }
            if (!any || pos_ >= src_.size() || src_[pos_] != '\'') return false;
            ++pos_;
            out = v;
            return true;
        }

        // `:DEF:SYM` (armasm64, case-insensitive)
        if (syntax_ == ExprSyntax::ArmAsm && pos_ + 5 <= src_.size() &&
            iequals(src_.substr(pos_, 5), ":def:")) {
            pos_ += 5;
            skip_ws();
            std::size_t st = pos_;
            while (pos_ < src_.size() && is_ident_cont_ch(src_[pos_])) ++pos_;
            if (pos_ == st) return false;
            int64_t dummy = 0;
            out = lookup_const(consts_, src_.substr(st, pos_ - st), case_insensitive_, dummy) ? 1u : 0u;
            return true;
        }

        // `defined(SYM)` or `defined SYM`
        if (match_kw("defined")) {
            skip_ws();
            bool paren = false;
            if (pos_ < src_.size() && src_[pos_] == '(') {
                paren = true;
                ++pos_;
                skip_ws();
            }
            std::size_t st = pos_;
            while (pos_ < src_.size() && is_ident_cont_ch(src_[pos_])) ++pos_;
            if (pos_ == st) return false;
            std::string_view sym = src_.substr(st, pos_ - st);
            if (paren) {
                skip_ws();
                if (pos_ >= src_.size() || src_[pos_] != ')') return false;
                ++pos_;
            }
            int64_t dummy = 0;
            out = lookup_const(consts_, sym, case_insensitive_, dummy) ? 1u : 0u;
            return true;
        }

        // NASM `$FF` hex literal
        if (syntax_ == ExprSyntax::Nasm && src_[pos_] == '$' &&
            pos_ + 1 < src_.size() && is_hex_ch(src_[pos_ + 1])) {
            ++pos_;
            uint64_t v = 0;
            while (pos_ < src_.size() && (is_hex_ch(src_[pos_]) || src_[pos_] == '_')) {
                if (src_[pos_] != '_') v = (v << 4) | static_cast<uint64_t>(hex_digit(src_[pos_]));
                ++pos_;
            }
            out = v;
            return true;
        }

        // ARM `&FF` hex literal
        if (syntax_ == ExprSyntax::ArmAsm && src_[pos_] == '&' &&
            pos_ + 1 < src_.size() && is_hex_ch(src_[pos_ + 1])) {
            ++pos_;
            uint64_t v = 0;
            while (pos_ < src_.size() && (is_hex_ch(src_[pos_]) || src_[pos_] == '_')) {
                if (src_[pos_] != '_') v = (v << 4) | static_cast<uint64_t>(hex_digit(src_[pos_]));
                ++pos_;
            }
            out = v;
            return true;
        }

        // Numeric literal (0x/0b/0o, ARM 2_1010, NASM/MASM 0FFh / 1010b / 77q / 77o, decimal)
        if (src_[pos_] >= '0' && src_[pos_] <= '9') {
            return parse_number(out);
        }

        // Identifier (constant lookup)
        if (is_ident_start_ch(src_[pos_])) {
            std::size_t st = pos_;
            while (pos_ < src_.size() && is_ident_cont_ch(src_[pos_])) ++pos_;
            std::string_view sym = src_.substr(st, pos_ - st);
            int64_t iv = 0;
            if (lookup_const(consts_, sym, case_insensitive_, iv)) {
                out = static_cast<uint64_t>(iv);
                return true;
            }
            if (no_eval_) {
                out = 0;
                return true;
            }
            return false;
        }

        return false;
    }

    bool parse_number(uint64_t& out) noexcept {
        std::size_t st = pos_;
        while (pos_ < src_.size() &&
               (is_hex_ch(src_[pos_]) || src_[pos_] == '_' ||
                src_[pos_] == 'x' || src_[pos_] == 'X' ||
                src_[pos_] == 'o' || src_[pos_] == 'O' ||
                src_[pos_] == 'q' || src_[pos_] == 'Q' ||
                src_[pos_] == 'h' || src_[pos_] == 'H')) {
            ++pos_;
        }
        std::string_view tok = src_.substr(st, pos_ - st);
        if (tok.empty()) return false;

        int base = 10;
        const bool allow_suffix = (syntax_ == ExprSyntax::Nasm || syntax_ == ExprSyntax::Masm);
        if (tok.size() >= 2 && tok[0] == '0' && (tok[1] == 'x' || tok[1] == 'X')) {
            base = 16;
            tok.remove_prefix(2);
        } else if (allow_suffix && tok.size() >= 2 && (tok.back() == 'h' || tok.back() == 'H')) {
            // Check trailing `h`/`H` BEFORE `0b` prefix so `0Bh` / `0B8h` parse as hex!
            base = 16;
            tok.remove_suffix(1);
        } else if (tok.size() >= 2 && tok[0] == '0' && (tok[1] == 'b' || tok[1] == 'B')) {
            base = 2;
            tok.remove_prefix(2);
        } else if (tok.size() >= 2 && tok[0] == '0' && (tok[1] == 'o' || tok[1] == 'O')) {
            base = 8;
            tok.remove_prefix(2);
        } else if (syntax_ == ExprSyntax::ArmAsm && tok.size() >= 3 && tok[0] == '2' && tok[1] == '_') {
            base = 2;
            tok.remove_prefix(2);
        } else if (allow_suffix && tok.size() >= 2 && (tok.back() == 'b' || tok.back() == 'B')) {
            base = 2;
            tok.remove_suffix(1);
        } else if (allow_suffix && tok.size() >= 2 &&
                   (tok.back() == 'o' || tok.back() == 'O' || tok.back() == 'q' || tok.back() == 'Q')) {
            base = 8;
            tok.remove_suffix(1);
        }

        if (tok.empty()) return false;
        uint64_t val = 0;
        bool any = false;
        for (char c : tok) {
            if (c == '_') continue;
            int d = hex_digit(c);
            if (d < 0 || d >= base) return false;
            val = val * static_cast<uint64_t>(base) + static_cast<uint64_t>(d);
            any = true;
        }
        if (!any) return false;
        out = val;
        return true;
    }

    std::string_view src_;
    const StringMap<int64_t>& consts_;
    ExprSyntax syntax_;
    bool case_insensitive_;
    bool no_eval_ = false;
    std::size_t pos_ = 0;
    uint32_t depth_ = 0;
};

// ============================================================================
// Dialect-Native Preprocessor Engine
// ============================================================================
struct MacroDef {
    std::vector<std::string> params;
    std::vector<std::string> defaults;
    std::vector<std::string> locals;  // MASM LOCAL labels
    std::vector<std::string> body;
    bool is_nasm = false;
    bool is_masm = false;
    bool is_arm = false;
    bool case_insensitive = false;
};

struct SingleLineMacro {
    std::vector<std::string> params;  // empty for object-like
    std::string body;
    bool has_params = false;
    bool case_insensitive = false;
};

struct CondFrame {
    bool parent_active = true;
    bool this_active = true;
    bool any_taken = false;
};

bool has_preprocess_triggers(std::string_view src, Dialect dialect,
                             const TranslateOptions& opts) noexcept {
    if (!opts.defines.empty() || !opts.undefines.empty()) return true;
    // Fast byte scan for dialect-specific preprocessor keywords/directives
    std::size_t pos = 0;
    while (pos < src.size()) {
        std::size_t nl = src.find('\n', pos);
        std::string_view line = (nl == std::string_view::npos) ? src.substr(pos) : src.substr(pos, nl - pos);
        pos = (nl == std::string_view::npos) ? src.size() : nl + 1;
        auto t = trim_ws(line);
        if (t.empty()) continue;

        char c0 = t.front();
        if (c0 == '#') {
            auto after = trim_ws(t.substr(1));
            if (after.starts_with("define") || after.starts_with("undef") ||
                after.starts_with("include") ||
                after.starts_with("if") || after.starts_with("else") ||
                after.starts_with("elif") || after.starts_with("endif")) {
                return true;
            }
        }
        if (dialect == Dialect::GasAttX86_64 || dialect == Dialect::GasIntelX86_64 ||
            dialect == Dialect::GasAArch64) {
            if (c0 == '.') {
                auto sp = t.find_first_of(" \t");
                auto w = (sp == std::string_view::npos) ? t : t.substr(0, sp);
                if (iequals(w, ".macro") || iequals(w, ".rept") || iequals(w, ".irp") ||
                    iequals(w, ".equ") || iequals(w, ".set") || iequals(w, ".include") ||
                    iequals(w, ".if") || iequals(w, ".ifdef") || iequals(w, ".ifndef") ||
                    iequals(w, ".ifeq") || iequals(w, ".ifne") || iequals(w, ".ifb") ||
                    iequals(w, ".ifnb")) {
                    return true;
                }
            }
        } else if (dialect == Dialect::NasmX86_64) {
            if (c0 == '%') return true;
            if (t.find(" equ ") != std::string_view::npos || t.find(" EQU ") != std::string_view::npos ||
                t.find("\tequ\t") != std::string_view::npos || t.find("\tEQU\t") != std::string_view::npos ||
                t.find(" equ\t") != std::string_view::npos || t.find("\tequ ") != std::string_view::npos ||
                t.find(" EQU\t") != std::string_view::npos || t.find("\tEQU ") != std::string_view::npos) {
                return true;
            }
        } else if (dialect == Dialect::MasmX86_64) {
            // Check for MACRO, REPT, REPEAT, IF, IFE, IFDEF, IFNDEF, EQU, TEXTEQU, INCLUDE, ` = `
            auto sp = t.find_first_of(" \t");
            auto w0 = (sp == std::string_view::npos) ? t : t.substr(0, sp);
            if (iequals(w0, "if") || iequals(w0, "ife") || iequals(w0, "ifdef") ||
                iequals(w0, "ifndef") || iequals(w0, "rept") || iequals(w0, "repeat") ||
                iequals(w0, "include")) {
                return true;
            }
            if (sp != std::string_view::npos) {
                auto rest = trim_ws(t.substr(sp));
                auto sp2 = rest.find_first_of(" \t");
                auto w1 = (sp2 == std::string_view::npos) ? rest : rest.substr(0, sp2);
                if (iequals(w1, "macro") || iequals(w1, "equ") || iequals(w1, "textequ") || w1 == "=") {
                    return true;
                }
            }
        } else if (dialect == Dialect::ArmAsm64) {
            auto sp = t.find_first_of(" \t");
            auto w0 = (sp == std::string_view::npos) ? t : t.substr(0, sp);
            if (iequals(w0, "macro") || iequals(w0, "while") || iequals(w0, "if") || w0 == "[" ||
                iequals(w0, "include") || iequals(w0, "get")) {
                return true;
            }
            if (sp != std::string_view::npos) {
                auto rest = trim_ws(t.substr(sp));
                auto sp2 = rest.find_first_of(" \t");
                auto w1 = (sp2 == std::string_view::npos) ? rest : rest.substr(0, sp2);
                if (iequals(w1, "equ") || iequals(w1, "seta")) {
                    return true;
                }
            }
        }
    }
    return false;
}

std::vector<std::string_view> split_macro_args(std::string_view s) {
    std::vector<std::string_view> out;
    int paren = 0;
    int bracket = 0;
    int angle = 0;
    bool in_str = false;
    char quote = 0;
    std::size_t start = 0;
    for (std::size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (in_str) {
            if (c == '\\' && i + 1 < s.size()) ++i;
            else if (c == quote) in_str = false;
            continue;
        }
        if (c == '"' || c == '\'') { in_str = true; quote = c; }
        else if (c == '(') ++paren;
        else if (c == ')') { if (paren > 0) --paren; }
        else if (c == '[') ++bracket;
        else if (c == ']') { if (bracket > 0) --bracket; }
        else if (c == '<') ++angle;
        else if (c == '>') { if (angle > 0) --angle; }
        else if (c == ',' && paren == 0 && bracket == 0 && angle == 0) {
            out.push_back(trim_ws(s.substr(start, i - start)));
            start = i + 1;
        }
    }
    auto tail = trim_ws(s.substr(start));
    if (!tail.empty() || !out.empty()) out.push_back(tail);
    return out;
}

std::string strip_pp_comment(std::string_view line, Dialect dialect, bool allow_hash_comment = false) {
    // Strip `//`, `;` (for NASM/MASM/ARM), `#` (optional for GAS non-`#` directives), and inline `/* ... */`
    std::string out;
    bool used_out = false;
    bool in_str = false;
    char quote = 0;
    std::size_t cut = line.size();
    for (std::size_t i = 0; i < line.size(); ++i) {
        char c = line[i];
        if (in_str) {
            if (used_out) out.push_back(c);
            if (c == '\\' && i + 1 < line.size()) {
                ++i;
                if (used_out) out.push_back(line[i]);
            } else if (c == quote) {
                in_str = false;
            }
            continue;
        }
        if (c == '"' || c == '\'') {
            in_str = true;
            quote = c;
            if (used_out) out.push_back(c);
            continue;
        }
        if (c == '/' && i + 1 < line.size() && line[i + 1] == '/') {
            cut = i;
            break;
        }
        if (c == '/' && i + 1 < line.size() && line[i + 1] == '*') {
            if (!used_out) {
                out.assign(line.data(), i);
                used_out = true;
            }
            auto end = line.find("*/", i + 2);
            if (end == std::string_view::npos) {
                cut = i;
                break;
            }
            out.push_back(' ');
            i = end + 1;
            continue;
        }
        if (allow_hash_comment && c == '#') {
            cut = i;
            break;
        }
        if ((dialect == Dialect::NasmX86_64 || dialect == Dialect::MasmX86_64 ||
             dialect == Dialect::ArmAsm64) && c == ';') {
            cut = i;
            break;
        }
        if (used_out) out.push_back(c);
    }
    if (used_out) return std::string(trim_ws(out));
    return std::string(trim_ws(line.substr(0, cut)));
}

class Preprocessor {
public:
    Preprocessor(Dialect dialect, const TranslateOptions& opts)
        : dialect_(dialect),
          syntax_(dialect == Dialect::NasmX86_64 ? ExprSyntax::Nasm
                  : dialect == Dialect::MasmX86_64 ? ExprSyntax::Masm
                  : dialect == Dialect::ArmAsm64 ? ExprSyntax::ArmAsm
                  : ExprSyntax::Gas),
          ci_(dialect == Dialect::MasmX86_64 || dialect == Dialect::ArmAsm64) {
        // Seed default platform macros so real-world .S files select valid paths cleanly
        if (dialect == Dialect::GasAttX86_64 || dialect == Dialect::GasIntelX86_64) {
            consts_["__x86_64__"] = 1;
            consts_["__ELF__"] = 1;
        } else if (dialect == Dialect::GasAArch64) {
            consts_["__aarch64__"] = 1;
            consts_["__ELF__"] = 1;
        } else if (dialect == Dialect::MasmX86_64) {
            consts_["_win64"] = 1;
        } else if (dialect == Dialect::ArmAsm64) {
            consts_["_m_arm64"] = 1;
        }

        // Apply CLI `-D NAME[=VAL]` overrides
        for (const auto& [k, v] : opts.defines) {
            std::string kk = key(k);
            if (v.empty()) {
                consts_.erase(kk);
                single_macros_[kk] = SingleLineMacro{{}, {}, false, ci_};
            } else {
                int64_t iv = 0;
                if (eval_const_expr(v, consts_, syntax_, iv)) {
                    consts_[kk] = iv;
                    single_macros_.erase(kk);
                } else {
                    consts_.erase(kk);
                    single_macros_[kk] = SingleLineMacro{{}, v, false, ci_};
                }
            }
        }

        // Apply CLI `-U NAME` undefines (can undefine built-in platform macros too)
        for (const auto& u : opts.undefines) {
            std::string kk = key(u);
            consts_.erase(kk);
            single_macros_.erase(kk);
        }

        include_dirs_ = opts.include_dirs;
        if (!opts.source_name.empty() && opts.source_name != "-" && opts.source_name != "<stdin>") {
            // If source_name ends with ` (+N files)`, extract the first file path
            std::string_view sname = opts.source_name;
            if (auto p = sname.find(" (+"); p != std::string_view::npos) sname = sname.substr(0, p);
            std::error_code ec;
            auto parent = std::filesystem::path(sname).parent_path();
            if (!parent.empty() && std::filesystem::exists(parent, ec)) {
                cur_dir_stack_.push_back(parent);
            }
        }
    }

    PreprocessResult run(std::string_view src) {
        std::vector<std::string_view> lines;
        lines.reserve(src.size() / 24 + 16);
        std::size_t pos = 0;
        while (pos < src.size()) {
            std::size_t nl = src.find('\n', pos);
            std::string_view l = (nl == std::string_view::npos) ? src.substr(pos) : src.substr(pos, nl - pos);
            pos = (nl == std::string_view::npos) ? src.size() : nl + 1;
            if (!l.empty() && l.back() == '\r') l.remove_suffix(1);
            lines.push_back(l);
        }

        out_.reserve(src.size() + 4096);
        process_lines(lines, 0);

        PreprocessResult res;
        res.owned_text = std::move(out_);
        res.has_owned = true;
        res.text = res.owned_text;
        res.consts = std::move(consts_);
        res.macros_expanded = macros_expanded_;
        res.truncated = truncated_;
        return res;
    }

private:
    std::string key(std::string_view s) const {
        return ci_ ? to_lower_ascii(s) : std::string(s);
    }

    bool bump_step() noexcept {
        if (++steps_ > kMaxPreprocessSteps) {
            truncated_ = true;
            return false;
        }
        return !truncated_;
    }

    const SingleLineMacro* find_single_macro(std::string_view tok) const {
        if (!ci_) {
            if (auto it = single_macros_.find(tok); it != single_macros_.end()) return &it->second;
            // NASM `%idefine` fallback: lowercase lookup and check `case_insensitive`
            if (dialect_ == Dialect::NasmX86_64) {
                char buf[128];
                std::string_view lo = lower_stack(tok, buf);
                if (!lo.empty()) {
                    if (auto it = single_macros_.find(lo); it != single_macros_.end() && it->second.case_insensitive) {
                        return &it->second;
                    }
                } else {
                    std::string los = to_lower_ascii(tok);
                    if (auto it = single_macros_.find(los); it != single_macros_.end() && it->second.case_insensitive) {
                        return &it->second;
                    }
                }
            }
            return nullptr;
        }
        char buf[128];
        std::string_view lo = lower_stack(tok, buf);
        if (!lo.empty()) {
            auto it = single_macros_.find(lo);
            return (it != single_macros_.end()) ? &it->second : nullptr;
        }
        std::string los = to_lower_ascii(tok);
        auto it = single_macros_.find(los);
        return (it != single_macros_.end()) ? &it->second : nullptr;
    }

    const MacroDef* find_macro(std::string_view tok) const {
        if (!ci_) {
            if (auto it = macros_.find(tok); it != macros_.end()) return &it->second;
            // NASM `%imacro` fallback: lowercase lookup and check `case_insensitive`
            if (dialect_ == Dialect::NasmX86_64) {
                char buf[128];
                std::string_view lo = lower_stack(tok, buf);
                if (!lo.empty()) {
                    if (auto it = macros_.find(lo); it != macros_.end() && it->second.case_insensitive) {
                        return &it->second;
                    }
                } else {
                    std::string los = to_lower_ascii(tok);
                    if (auto it = macros_.find(los); it != macros_.end() && it->second.case_insensitive) {
                        return &it->second;
                    }
                }
            }
            return nullptr;
        }
        char buf[128];
        std::string_view lo = lower_stack(tok, buf);
        if (!lo.empty()) {
            auto it = macros_.find(lo);
            return (it != macros_.end()) ? &it->second : nullptr;
        }
        std::string los = to_lower_ascii(tok);
        auto it = macros_.find(los);
        return (it != macros_.end()) ? &it->second : nullptr;
    }

    bool is_active() const noexcept {
        return cond_stack_.empty() || cond_stack_.back().this_active;
    }

    bool eval_cond(std::string_view expr) const noexcept {
        int64_t v = 0;
        if (eval_const_expr(expr, consts_, syntax_, v)) return v != 0;
        return false;
    }

    bool is_defined(std::string_view sym) const {
        int64_t dummy = 0;
        if (lookup_const(consts_, sym, ci_, dummy)) return true;
        return find_single_macro(sym) != nullptr || find_macro(sym) != nullptr;
    }

    void emit_line(std::string_view line) {
        if (out_lines_ >= kMaxOutputLines || out_.size() + line.size() + 1 > kMaxOutputBytes) {
            truncated_ = true;
            return;
        }
        out_.append(line);
        out_.push_back('\n');
        ++out_lines_;
    }

    // Substitute object-like and function-like single-line defines (`#define`, `%define`, `TEXTEQU`)
    std::string apply_single_macros(std::string_view line) {
        if (single_macros_.empty()) return std::string(line);
        std::string cur(line);
        for (int pass = 0; pass < 4 && !truncated_; ++pass) {
            bool changed = false;
            std::string next;
            next.reserve(std::min<std::size_t>(cur.size() + 32, kMaxExpandedLineBytes));
            bool in_str = false;
            char qch = 0;
            std::size_t i = 0;
            while (i < cur.size()) {
                if (next.size() > kMaxExpandedLineBytes) {
                    truncated_ = true;
                    return {};
                }
                char c = cur[i];
                if (in_str) {
                    next.push_back(c);
                    if (c == '\\' && i + 1 < cur.size()) next.push_back(cur[++i]);
                    else if (c == qch) in_str = false;
                    ++i;
                    continue;
                }
                if (c == '"' || c == '\'') { in_str = true; qch = c; next.push_back(c); ++i; continue; }
                if (is_ident_start_ch(c)) {
                    std::size_t st = i;
                    while (i < cur.size() && is_ident_cont_ch(cur[i])) ++i;
                    std::string_view tok(cur.data() + st, i - st);
                    const SingleLineMacro* sm = find_single_macro(tok);
                    if (sm) {
                        if (!sm->has_params) {
                            if (next.size() + sm->body.size() > kMaxExpandedLineBytes) {
                                truncated_ = true;
                                return {};
                            }
                            next.append(sm->body);
                            changed = true;
                            continue;
                        }
                        // Function-like macro invocation: `NAME(a, b)` (quote-aware `)` scan)
                        std::size_t j = i;
                        while (j < cur.size() && (cur[j] == ' ' || cur[j] == '\t')) ++j;
                        if (j < cur.size() && cur[j] == '(') {
                            int depth = 1;
                            bool arg_str = false;
                            char arg_q = 0;
                            std::size_t arg_start = j + 1;
                            ++j;
                            while (j < cur.size() && depth > 0) {
                                char ac = cur[j];
                                if (arg_str) {
                                    if (ac == '\\' && j + 1 < cur.size()) ++j;
                                    else if (ac == arg_q) arg_str = false;
                                } else if (ac == '"' || ac == '\'') {
                                    arg_str = true;
                                    arg_q = ac;
                                } else if (ac == '(') {
                                    ++depth;
                                } else if (ac == ')') {
                                    --depth;
                                }
                                ++j;
                            }
                            if (depth == 0) {
                                auto args = split_macro_args(
                                    std::string_view(cur.data() + arg_start, (j - 1) - arg_start));
                                std::string expanded = substitute_params(sm->body, sm->params, args);
                                if (next.size() + expanded.size() > kMaxExpandedLineBytes) {
                                    truncated_ = true;
                                    return {};
                                }
                                next.append(expanded);
                                i = j;
                                changed = true;
                                continue;
                            }
                        }
                    }
                    next.append(tok);
                    continue;
                }
                next.push_back(c);
                ++i;
            }
            cur = std::move(next);
            if (!changed) break;
        }
        return cur;
    }

    std::string substitute_params(std::string_view body,
                                  const std::vector<std::string>& params,
                                  const std::vector<std::string_view>& args) {
        std::string out;
        out.reserve(std::min<std::size_t>(body.size() + 32, kMaxExpandedLineBytes));
        std::size_t i = 0;
        while (i < body.size()) {
            if (out.size() > kMaxExpandedLineBytes) {
                truncated_ = true;
                return {};
            }
            if (is_macro_param_start_ch(body[i])) {
                std::size_t st = i;
                while (i < body.size() && is_macro_param_cont_ch(body[i])) ++i;
                std::string_view tok = body.substr(st, i - st);
                bool replaced = false;
                for (std::size_t pi = 0; pi < params.size(); ++pi) {
                    if (tok == params[pi]) {
                        if (pi < args.size()) {
                            if (out.size() + args[pi].size() > kMaxExpandedLineBytes) {
                                truncated_ = true;
                                return {};
                            }
                            out.append(args[pi]);
                        }
                        replaced = true;
                        break;
                    }
                }
                if (!replaced) out.append(tok);
            } else {
                out.push_back(body[i++]);
            }
        }
        return out;
    }

    void expand_macro(const MacroDef& md, std::string_view arg_str, std::string_view arm_label,
                      uint32_t depth) {
        if (depth >= kMaxExpansionDepth || !bump_step()) return;
        ++macros_expanded_;
        uint64_t uid = ++unique_counter_;
        auto args = arg_str.empty() ? std::vector<std::string_view>{} : split_macro_args(arg_str);

        std::vector<std::string> inst_lines;
        inst_lines.reserve(md.body.size());
        std::string uid_str;
        append_u64(uid_str, uid);
        std::size_t total_inst_bytes = 0;

        for (const std::string& bline : md.body) {
            if (!bump_step()) return;
            std::string exp;
            exp.reserve(std::min<std::size_t>(bline.size() + 32, kMaxExpandedLineBytes));

            if (md.is_nasm) {
                // Substitute `%%local`, `%0`, `%1..%N`, `%{N}`
                for (std::size_t i = 0; i < bline.size(); ) {
                    if (exp.size() > kMaxExpandedLineBytes) { truncated_ = true; return; }
                    if (bline[i] == '%' && i + 1 < bline.size()) {
                        if (bline[i + 1] == '%') {
                            i += 2;
                            std::size_t st = i;
                            while (i < bline.size() && is_macro_param_cont_ch(bline[i])) ++i;
                            exp.append(".Lmac_");
                            exp.append(uid_str);
                            exp.push_back('_');
                            exp.append(bline.data() + st, i - st);
                            continue;
                        }
                        if (bline[i + 1] == '0' && (i + 2 >= bline.size() || bline[i + 2] < '0' || bline[i + 2] > '9')) {
                            append_u64(exp, args.size());
                            i += 2;
                            continue;
                        }
                        if (bline[i + 1] >= '1' && bline[i + 1] <= '9') {
                            std::size_t j = i + 1;
                            uint32_t pn = 0;
                            while (j < bline.size() && bline[j] >= '0' && bline[j] <= '9') {
                                if (pn < 10000) pn = pn * 10u + static_cast<uint32_t>(bline[j] - '0');
                                ++j;
                            }
                            if (pn >= 1 && pn <= args.size()) exp.append(args[pn - 1]);
                            i = j;
                            continue;
                        }
                        if (bline[i + 1] == '{') {
                            auto rb = bline.find('}', i + 2);
                            if (rb != std::string::npos) {
                                uint32_t pn = 0;
                                if (parse_u32_strict(std::string_view(bline).substr(i + 2, rb - (i + 2)), pn) &&
                                    pn >= 1 && pn <= args.size()) {
                                    exp.append(args[pn - 1]);
                                    i = rb + 1;
                                    continue;
                                }
                            }
                        }
                    }
                    exp.push_back(bline[i++]);
                }
            } else if (md.is_arm) {
                // Substitute `$param` and `$label` (using `is_macro_param_*` so `$param.` works!)
                for (std::size_t i = 0; i < bline.size(); ) {
                    if (exp.size() > kMaxExpandedLineBytes) { truncated_ = true; return; }
                    if (bline[i] == '$' && i + 1 < bline.size() && is_macro_param_start_ch(bline[i + 1])) {
                        ++i;
                        std::size_t st = i;
                        while (i < bline.size() && is_macro_param_cont_ch(bline[i])) ++i;
                        std::string_view pname(bline.data() + st, i - st);
                        bool replaced = false;
                        if (!md.locals.empty() && iequals(pname, md.locals[0])) {
                            exp.append(arm_label);
                            replaced = true;
                        } else {
                            for (std::size_t pi = 0; pi < md.params.size(); ++pi) {
                                if (iequals(pname, md.params[pi])) {
                                    if (pi < args.size()) exp.append(args[pi]);
                                    else if (pi < md.defaults.size()) exp.append(md.defaults[pi]);
                                    replaced = true;
                                    break;
                                }
                            }
                        }
                        if (!replaced) {
                            exp.push_back('$');
                            exp.append(pname);
                        }
                        if (i < bline.size() && bline[i] == '.') ++i;  // ARM `$param.` concatenation dot
                        continue;
                    }
                    exp.push_back(bline[i++]);
                }
            } else if (md.is_masm) {
                // MASM: identifier-based parameter + LOCAL substitution (case-insensitive)
                for (std::size_t i = 0; i < bline.size(); ) {
                    if (exp.size() > kMaxExpandedLineBytes) { truncated_ = true; return; }
                    if (is_macro_param_start_ch(bline[i])) {
                        std::size_t st = i;
                        while (i < bline.size() && is_macro_param_cont_ch(bline[i])) ++i;
                        std::string_view tok(bline.data() + st, i - st);
                        bool replaced = false;
                        for (const auto& loc : md.locals) {
                            if (iequals(tok, loc)) {
                                exp.append(".Lmac_");
                                exp.append(uid_str);
                                exp.push_back('_');
                                exp.append(loc);
                                replaced = true;
                                break;
                            }
                        }
                        if (!replaced) {
                            for (std::size_t pi = 0; pi < md.params.size(); ++pi) {
                                if (iequals(tok, md.params[pi])) {
                                    if (pi < args.size()) exp.append(args[pi]);
                                    else if (pi < md.defaults.size()) exp.append(md.defaults[pi]);
                                    replaced = true;
                                    break;
                                }
                            }
                        }
                        if (!replaced) exp.append(tok);
                    } else {
                        exp.push_back(bline[i++]);
                    }
                }
            } else {
                // GAS: `\param`, `\()`, `\@`
                for (std::size_t i = 0; i < bline.size(); ) {
                    if (exp.size() > kMaxExpandedLineBytes) { truncated_ = true; return; }
                    if (bline[i] == '\\' && i + 1 < bline.size()) {
                        if (bline[i + 1] == '@') {
                            exp.append(uid_str);
                            i += 2;
                            continue;
                        }
                        if (bline[i + 1] == '(' && i + 2 < bline.size() && bline[i + 2] == ')') {
                            i += 3;  // GAS token-pasting `\()`
                            continue;
                        }
                        if (is_macro_param_start_ch(bline[i + 1])) {
                            ++i;
                            std::size_t st = i;
                            while (i < bline.size() && is_macro_param_cont_ch(bline[i])) ++i;
                            std::string_view pname(bline.data() + st, i - st);
                            bool replaced = false;
                            for (std::size_t pi = 0; pi < md.params.size(); ++pi) {
                                if (pname == md.params[pi]) {
                                    if (pi < args.size()) exp.append(args[pi]);
                                    else if (pi < md.defaults.size()) exp.append(md.defaults[pi]);
                                    replaced = true;
                                    break;
                                }
                            }
                            if (!replaced) {
                                exp.push_back('\\');
                                exp.append(pname);
                            }
                            continue;
                        }
                    }
                    exp.push_back(bline[i++]);
                }
            }
            total_inst_bytes += exp.size();
            if (total_inst_bytes > kMaxOutputBytes - std::min(out_.size(), kMaxOutputBytes)) {
                truncated_ = true;
                return;
            }
            inst_lines.push_back(std::move(exp));
        }

        std::vector<std::string_view> views;
        views.reserve(inst_lines.size());
        for (const auto& s : inst_lines) views.push_back(s);
        process_lines(views, depth + 1);
    }

    void process_include(std::string_view raw_arg, bool angle_bracket, uint32_t depth) {
        if (include_depth_ >= kMaxIncludeDepth || truncated_) return;
        std::string_view arg = trim_ws(raw_arg);
        if (arg.empty()) return;

        // Strip matching quotes or `<...>`
        if (arg.size() >= 2 &&
            ((arg.front() == '"' && arg.back() == '"') ||
             (arg.front() == '\'' && arg.back() == '\'') ||
             (arg.front() == '<' && arg.back() == '>'))) {
            if (arg.front() == '<') angle_bracket = true;
            arg = arg.substr(1, arg.size() - 2);
        }
        if (arg.empty()) return;

        std::filesystem::path req(arg);
        std::filesystem::path found;
        std::error_code ec;

        auto try_candidate = [&](const std::filesystem::path& cand) -> bool {
            if (std::filesystem::is_regular_file(cand, ec)) {
                found = cand;
                return true;
            }
            return false;
        };

        if (req.is_absolute()) {
            (void)try_candidate(req);
        } else {
            // Quoted includes search current file's directory first, then `-I` dirs.
            // Angle-bracket `<...>` includes search `-I` dirs only (missing system headers cleanly skipped).
            if (!angle_bracket && !cur_dir_stack_.empty()) {
                (void)try_candidate(cur_dir_stack_.back() / req);
            }
            if (found.empty()) {
                for (const auto& dir : include_dirs_) {
                    if (try_candidate(std::filesystem::path(dir) / req)) break;
                }
            }
            if (found.empty() && !angle_bracket) {
                (void)try_candidate(req);
            }
        }
        if (found.empty()) return;

        std::ifstream ifs(found, std::ios::binary | std::ios::ate);
        if (!ifs) return;
        auto sz = ifs.tellg();
        if (sz <= 0) return;
        std::size_t usz = static_cast<std::size_t>(sz);
        if (usz > kMaxOutputBytes || total_included_bytes_ + usz > kMaxOutputBytes) {
            truncated_ = true;
            return;
        }
        std::string buf(usz, '\0');
        ifs.seekg(0, std::ios::beg);
        ifs.read(buf.data(), sz);
        buf.resize(static_cast<std::size_t>(ifs.gcount()));
        total_included_bytes_ += buf.size();

        // Store in deque so previously pushed buffers never move or invalidate string_views!
        included_bufs_.push_back(std::move(buf));
        std::string_view inc_sv = included_bufs_.back();

        std::vector<std::string_view> inc_lines;
        inc_lines.reserve(inc_sv.size() / 24 + 8);
        std::size_t p = 0;
        while (p < inc_sv.size()) {
            std::size_t nl = inc_sv.find('\n', p);
            std::string_view l = (nl == std::string_view::npos) ? inc_sv.substr(p) : inc_sv.substr(p, nl - p);
            p = (nl == std::string_view::npos) ? inc_sv.size() : nl + 1;
            if (!l.empty() && l.back() == '\r') l.remove_suffix(1);
            inc_lines.push_back(l);
        }

        cur_dir_stack_.push_back(found.parent_path());
        ++include_depth_;
        process_lines(inc_lines, depth);
        --include_depth_;
        cur_dir_stack_.pop_back();
    }

    bool handle_dialect_include(std::string_view t, uint32_t depth) {
        if (t.empty()) return false;
        auto sp = t.find_first_of(" \t");
        if (sp == std::string_view::npos) return false;
        std::string_view w0 = t.substr(0, sp);
        std::string_view rest = trim_ws(t.substr(sp));
        if ((dialect_ == Dialect::GasAttX86_64 || dialect_ == Dialect::GasIntelX86_64 ||
             dialect_ == Dialect::GasAArch64) && iequals(w0, ".include")) {
            std::string cleaned = strip_pp_comment(rest, dialect_, true);
            process_include(cleaned, false, depth);
            return true;
        }
        if (dialect_ == Dialect::NasmX86_64 && iequals(w0, "%include")) {
            std::string cleaned = strip_pp_comment(rest, dialect_);
            process_include(cleaned, false, depth);
            return true;
        }
        if (dialect_ == Dialect::MasmX86_64 && iequals(w0, "include")) {
            std::string cleaned = strip_pp_comment(rest, dialect_);
            process_include(cleaned, false, depth);
            return true;
        }
        if (dialect_ == Dialect::ArmAsm64 && (iequals(w0, "include") || iequals(w0, "get"))) {
            std::string cleaned = strip_pp_comment(rest, dialect_);
            process_include(cleaned, false, depth);
            return true;
        }
        return false;
    }

    void process_lines(const std::vector<std::string_view>& lines, uint32_t depth) {
        if (depth >= kMaxExpansionDepth || truncated_) return;

        for (std::size_t li = 0; li < lines.size(); ++li) {
            if (!bump_step()) return;
            if (truncated_) return;
            std::string_view raw = lines[li];
            std::string_view t = trim_ws(raw);

            // Handle C-style `#if/#ifdef/#ifndef/#elif/#else/#endif/#define/#undef` across ALL dialects
            if (!t.empty() && t.front() == '#') {
                std::string cleaned = strip_pp_comment(t.substr(1), dialect_);
                auto sp = cleaned.find_first_of(" \t");
                std::string_view dir = (sp == std::string_view::npos) ? std::string_view(cleaned)
                                                                      : std::string_view(cleaned).substr(0, sp);
                std::string_view arg = (sp == std::string_view::npos) ? std::string_view{}
                                                                      : trim_ws(std::string_view(cleaned).substr(sp));
                if (dir == "ifdef" || dir == "ifndef") {
                    bool parent = is_active();
                    bool cond = parent && (dir == "ifdef" ? is_defined(arg) : !is_defined(arg));
                    cond_stack_.push_back(CondFrame{parent, cond, cond});
                    continue;
                }
                if (dir == "if") {
                    bool parent = is_active();
                    bool cond = parent && eval_cond(arg);
                    cond_stack_.push_back(CondFrame{parent, cond, cond});
                    continue;
                }
                if (dir == "elif") {
                    if (!cond_stack_.empty()) {
                        auto& cf = cond_stack_.back();
                        if (!cf.parent_active || cf.any_taken) {
                            cf.this_active = false;
                        } else {
                            cf.this_active = eval_cond(arg);
                            if (cf.this_active) cf.any_taken = true;
                        }
                    }
                    continue;
                }
                if (dir == "else") {
                    if (!cond_stack_.empty()) {
                        auto& cf = cond_stack_.back();
                        cf.this_active = cf.parent_active && !cf.any_taken;
                        cf.any_taken = true;
                    }
                    continue;
                }
                if (dir == "endif") {
                    if (!cond_stack_.empty()) cond_stack_.pop_back();
                    continue;
                }
                if (!is_active()) continue;

                if (dir == "include") {
                    process_include(arg, false, depth);
                    continue;
                }
                if (dir == "define") {
                    parse_single_define(arg);
                    continue;
                }
                if (dir == "undef") {
                    std::string k = key(arg);
                    consts_.erase(k);
                    single_macros_.erase(k);
                    continue;
                }
                // Pass through unknown `#` lines (e.g., GAS comments `# ...`)
                emit_line(raw);
                continue;
            }

            // Dialect-specific conditional directives (must be tracked even when !is_active())
            if (handle_dialect_cond(t)) continue;
            if (!is_active()) continue;

            // Dialect-specific include directives (`.include`, `%include`, `INCLUDE`, `GET`)
            if (handle_dialect_include(t, depth)) continue;

            // Dialect-specific multi-line macro & repeat blocks
            if (handle_dialect_block(lines, li, depth)) continue;

            // Dialect-specific constant / define directives
            if (handle_dialect_const(t)) continue;

            // Apply single-line defines (`#define`, `%define`, `TEXTEQU`)
            std::string sub_buf;
            std::string_view line_after_sub = raw;
            if (!single_macros_.empty()) {
                sub_buf = apply_single_macros(raw);
                line_after_sub = sub_buf;
            }

            // Check multi-line macro invocation!
            if (!macros_.empty()) {
                std::string_view ts = trim_ws(line_after_sub);
                if (!ts.empty()) {
                    // For armasm64: optional leading `$label` before macro name
                    std::string_view arm_lbl;
                    auto sp = ts.find_first_of(" \t");
                    std::string_view w0 = (sp == std::string_view::npos) ? ts : ts.substr(0, sp);
                    std::string_view rest = (sp == std::string_view::npos) ? std::string_view{} : trim_ws(ts.substr(sp));

                    const MacroDef* md_hit = find_macro(w0);
                    if (md_hit) {
                        expand_macro(*md_hit, rest, arm_lbl, depth);
                        continue;
                    }
                    if (dialect_ == Dialect::ArmAsm64 && !rest.empty() && !w0.ends_with(":")) {
                        auto sp2 = rest.find_first_of(" \t");
                        std::string_view w1 = (sp2 == std::string_view::npos) ? rest : rest.substr(0, sp2);
                        std::string_view rest2 = (sp2 == std::string_view::npos) ? std::string_view{} : trim_ws(rest.substr(sp2));
                        const MacroDef* md_hit2 = find_macro(w1);
                        if (md_hit2) {
                            expand_macro(*md_hit2, rest2, w0, depth);
                            continue;
                        }
                    }
                }
            }

            emit_line(line_after_sub);
        }
    }

    void parse_single_define(std::string_view arg, bool force_ci = false) {
        arg = trim_ws(arg);
        if (arg.empty() || !is_ident_start_ch(arg.front())) return;
        std::size_t i = 0;
        while (i < arg.size() && is_ident_cont_ch(arg[i])) ++i;
        std::string_view name = arg.substr(0, i);
        bool is_ci = ci_ || force_ci;
        std::string mk = is_ci ? to_lower_ascii(name) : std::string(name);

        // Function-like `NAME(a, b) body` (no space between NAME and '(')
        if (i < arg.size() && arg[i] == '(') {
            auto rp = arg.find(')', i + 1);
            if (rp == std::string_view::npos) return;
            SingleLineMacro sm;
            sm.has_params = true;
            sm.case_insensitive = is_ci;
            for (auto p : split_macro_args(arg.substr(i + 1, rp - (i + 1)))) {
                if (!p.empty()) sm.params.emplace_back(p);
            }
            sm.body = std::string(trim_ws(arg.substr(rp + 1)));
            consts_.erase(mk);
            single_macros_[mk] = std::move(sm);
            return;
        }

        std::string_view val = trim_ws(arg.substr(i));
        if (val.empty()) {
            consts_[mk] = 1;
            single_macros_.erase(mk);
            return;
        }
        int64_t iv = 0;
        if (eval_const_expr(val, consts_, syntax_, iv)) {
            consts_[mk] = iv;
            // Store evaluated numeric value so self-referential `#define A A + 1` never spirals
            std::string dec;
            append_i64(dec, iv);
            single_macros_[mk] = SingleLineMacro{{}, std::move(dec), false, is_ci};
        } else {
            consts_.erase(mk);
            single_macros_[mk] = SingleLineMacro{{}, std::string(val), false, is_ci};
        }
    }

    bool handle_dialect_cond(std::string_view t) {
        if (t.empty()) return false;
        auto sp = t.find_first_of(" \t");
        std::string_view w0 = (sp == std::string_view::npos) ? t : t.substr(0, sp);
        std::string_view arg = (sp == std::string_view::npos) ? std::string_view{} : trim_ws(t.substr(sp));
        auto clean = [&]() {
            bool is_gas = (dialect_ == Dialect::GasAttX86_64 || dialect_ == Dialect::GasIntelX86_64 ||
                           dialect_ == Dialect::GasAArch64);
            return strip_pp_comment(arg, dialect_, is_gas);
        };

        if (dialect_ == Dialect::GasAttX86_64 || dialect_ == Dialect::GasIntelX86_64 ||
            dialect_ == Dialect::GasAArch64) {
            if (w0.front() != '.') return false;
            if (iequals(w0, ".if") || iequals(w0, ".ifne")) {
                bool p = is_active(); bool c = p && eval_cond(clean());
                cond_stack_.push_back({p, c, c}); return true;
            }
            if (iequals(w0, ".ifeq")) {
                bool p = is_active(); bool c = p && !eval_cond(clean());
                cond_stack_.push_back({p, c, c}); return true;
            }
            if (iequals(w0, ".ifdef") || iequals(w0, ".ifndef")) {
                bool p = is_active();
                std::string ac = clean();
                bool c = p && (iequals(w0, ".ifdef") ? is_defined(ac) : !is_defined(ac));
                cond_stack_.push_back({p, c, c}); return true;
            }
            if (iequals(w0, ".ifb") || iequals(w0, ".ifnb")) {
                bool p = is_active();
                std::string ac = clean();
                bool c = p && (iequals(w0, ".ifb") ? ac.empty() : !ac.empty());
                cond_stack_.push_back({p, c, c}); return true;
            }
            if (iequals(w0, ".elseif")) {
                if (!cond_stack_.empty()) {
                    auto& cf = cond_stack_.back();
                    if (!cf.parent_active || cf.any_taken) cf.this_active = false;
                    else { cf.this_active = eval_cond(clean()); if (cf.this_active) cf.any_taken = true; }
                }
                return true;
            }
            if (iequals(w0, ".else")) {
                if (!cond_stack_.empty()) {
                    auto& cf = cond_stack_.back();
                    cf.this_active = cf.parent_active && !cf.any_taken;
                    cf.any_taken = true;
                }
                return true;
            }
            if (iequals(w0, ".endif")) {
                if (!cond_stack_.empty()) cond_stack_.pop_back();
                return true;
            }
            return false;
        }

        if (dialect_ == Dialect::NasmX86_64) {
            if (w0.front() != '%') return false;
            if (iequals(w0, "%if")) {
                bool p = is_active(); bool c = p && eval_cond(clean());
                cond_stack_.push_back({p, c, c}); return true;
            }
            if (iequals(w0, "%ifdef") || iequals(w0, "%ifndef")) {
                bool p = is_active();
                std::string ac = clean();
                bool c = p && (iequals(w0, "%ifdef") ? is_defined(ac) : !is_defined(ac));
                cond_stack_.push_back({p, c, c}); return true;
            }
            if (iequals(w0, "%ifidn") || iequals(w0, "%ifidni")) {
                bool p = is_active();
                std::string ac = clean();
                auto parts = split_macro_args(ac);
                bool eq = (parts.size() >= 2) &&
                          (iequals(w0, "%ifidn") ? (parts[0] == parts[1]) : iequals(parts[0], parts[1]));
                bool c = p && eq;
                cond_stack_.push_back({p, c, c}); return true;
            }
            if (iequals(w0, "%elif") || iequals(w0, "%elifdef") || iequals(w0, "%elifndef")) {
                if (!cond_stack_.empty()) {
                    auto& cf = cond_stack_.back();
                    if (!cf.parent_active || cf.any_taken) cf.this_active = false;
                    else {
                        std::string ac = clean();
                        bool c = iequals(w0, "%elif") ? eval_cond(ac)
                                 : (iequals(w0, "%elifdef") ? is_defined(ac) : !is_defined(ac));
                        cf.this_active = c;
                        if (c) cf.any_taken = true;
                    }
                }
                return true;
            }
            if (iequals(w0, "%else")) {
                if (!cond_stack_.empty()) {
                    auto& cf = cond_stack_.back();
                    cf.this_active = cf.parent_active && !cf.any_taken;
                    cf.any_taken = true;
                }
                return true;
            }
            if (iequals(w0, "%endif")) {
                if (!cond_stack_.empty()) cond_stack_.pop_back();
                return true;
            }
            return false;
        }

        if (dialect_ == Dialect::MasmX86_64) {
            if (iequals(w0, "if")) {
                bool p = is_active(); bool c = p && eval_cond(clean());
                cond_stack_.push_back({p, c, c}); return true;
            }
            if (iequals(w0, "ife")) {
                bool p = is_active(); bool c = p && !eval_cond(clean());
                cond_stack_.push_back({p, c, c}); return true;
            }
            if (iequals(w0, "ifdef") || iequals(w0, "ifndef")) {
                bool p = is_active();
                std::string ac = clean();
                bool c = p && (iequals(w0, "ifdef") ? is_defined(ac) : !is_defined(ac));
                cond_stack_.push_back({p, c, c}); return true;
            }
            if (iequals(w0, "elseif")) {
                if (!cond_stack_.empty()) {
                    auto& cf = cond_stack_.back();
                    if (!cf.parent_active || cf.any_taken) cf.this_active = false;
                    else { cf.this_active = eval_cond(clean()); if (cf.this_active) cf.any_taken = true; }
                }
                return true;
            }
            if (iequals(w0, "else")) {
                if (!cond_stack_.empty()) {
                    auto& cf = cond_stack_.back();
                    cf.this_active = cf.parent_active && !cf.any_taken;
                    cf.any_taken = true;
                }
                return true;
            }
            if (iequals(w0, "endif")) {
                if (!cond_stack_.empty()) cond_stack_.pop_back();
                return true;
            }
            return false;
        }

        if (dialect_ == Dialect::ArmAsm64) {
            if (iequals(w0, "if") || w0 == "[") {
                bool p = is_active(); bool c = p && eval_cond(clean());
                cond_stack_.push_back({p, c, c}); return true;
            }
            if (iequals(w0, "else") || w0 == "|") {
                if (!cond_stack_.empty()) {
                    auto& cf = cond_stack_.back();
                    cf.this_active = cf.parent_active && !cf.any_taken;
                    cf.any_taken = true;
                }
                return true;
            }
            if (iequals(w0, "endif") || w0 == "]") {
                if (!cond_stack_.empty()) cond_stack_.pop_back();
                return true;
            }
        }
        return false;
    }

    bool handle_dialect_block(const std::vector<std::string_view>& lines, std::size_t& li,
                              uint32_t depth) {
        std::string_view t = trim_ws(lines[li]);
        if (t.empty()) return false;
        auto sp = t.find_first_of(" \t");
        std::string_view w0 = (sp == std::string_view::npos) ? t : t.substr(0, sp);
        std::string_view rest = (sp == std::string_view::npos) ? std::string_view{} : trim_ws(t.substr(sp));

        // ---- GAS `.macro` / `.rept` / `.irp` ----
        if (dialect_ == Dialect::GasAttX86_64 || dialect_ == Dialect::GasIntelX86_64 ||
            dialect_ == Dialect::GasAArch64) {
            if (iequals(w0, ".macro")) {
                std::string hdr = strip_pp_comment(rest, dialect_);
                auto hsp = hdr.find_first_of(" \t,");
                std::string mname = (hsp == std::string::npos) ? hdr : hdr.substr(0, hsp);
                MacroDef md;
                if (hsp != std::string::npos) {
                    std::string_view pstr = trim_ws(std::string_view(hdr).substr(hsp));
                    if (!pstr.empty() && pstr.front() == ',') pstr = trim_ws(pstr.substr(1));
                    for (auto p : split_macro_args(pstr)) {
                        if (p.empty()) continue;
                        auto eq = p.find('=');
                        std::string_view pn = (eq == std::string_view::npos) ? p : trim_ws(p.substr(0, eq));
                        std::string_view dv = (eq == std::string_view::npos) ? std::string_view{} : trim_ws(p.substr(eq + 1));
                        // Strip `:req` / `:vararg` qualifiers
                        if (auto col = pn.find(':'); col != std::string_view::npos) pn = pn.substr(0, col);
                        md.params.emplace_back(pn);
                        md.defaults.emplace_back(dv);
                    }
                }
                int nest = 1;
                while (++li < lines.size()) {
                    auto lt = trim_ws(lines[li]);
                    auto lsp = lt.find_first_of(" \t");
                    auto lw = (lsp == std::string_view::npos) ? lt : lt.substr(0, lsp);
                    if (iequals(lw, ".macro")) ++nest;
                    else if (iequals(lw, ".endm")) {
                        if (--nest == 0) break;
                    }
                    md.body.emplace_back(lines[li]);
                }
                if (!mname.empty()) macros_[key(mname)] = std::move(md);
                return true;
            }
            if (iequals(w0, ".rept")) {
                std::string arg_clean = strip_pp_comment(rest, dialect_);
                int64_t count = 0;
                (void)eval_const_expr(arg_clean, consts_, syntax_, count);
                std::vector<std::string_view> body;
                int nest = 1;
                while (++li < lines.size()) {
                    auto lt = trim_ws(lines[li]);
                    auto lsp = lt.find_first_of(" \t");
                    auto lw = (lsp == std::string_view::npos) ? lt : lt.substr(0, lsp);
                    if (iequals(lw, ".rept") || iequals(lw, ".irp")) ++nest;
                    else if (iequals(lw, ".endr")) {
                        if (--nest == 0) break;
                    }
                    body.push_back(lines[li]);
                }
                if (count > 0) {
                    uint32_t n = static_cast<uint32_t>(std::min<int64_t>(count, kMaxRepeatCount));
                    for (uint32_t k = 0; k < n && bump_step(); ++k) {
                        process_lines(body, depth + 1);
                    }
                }
                return true;
            }
            if (iequals(w0, ".irp")) {
                std::string arg_clean = strip_pp_comment(rest, dialect_);
                auto parts = split_macro_args(arg_clean);
                std::vector<std::string_view> body;
                int nest = 1;
                while (++li < lines.size()) {
                    auto lt = trim_ws(lines[li]);
                    auto lsp = lt.find_first_of(" \t");
                    auto lw = (lsp == std::string_view::npos) ? lt : lt.substr(0, lsp);
                    if (iequals(lw, ".rept") || iequals(lw, ".irp")) ++nest;
                    else if (iequals(lw, ".endr")) {
                        if (--nest == 0) break;
                    }
                    body.push_back(lines[li]);
                }
                if (parts.size() >= 2) {
                    MacroDef tmp;
                    tmp.params.emplace_back(parts[0]);
                    for (auto bl : body) tmp.body.emplace_back(bl);
                    for (std::size_t vi = 1; vi < parts.size() && !truncated_; ++vi) {
                        expand_macro(tmp, parts[vi], {}, depth);
                    }
                }
                return true;
            }
            return false;
        }

        // ---- NASM `%macro` / `%imacro` / `%rep` ----
        if (dialect_ == Dialect::NasmX86_64) {
            if (iequals(w0, "%macro") || iequals(w0, "%imacro")) {
                std::string hdr = strip_pp_comment(rest, dialect_);
                auto hsp = hdr.find_first_of(" \t");
                std::string mname = (hsp == std::string::npos) ? hdr : hdr.substr(0, hsp);
                MacroDef md;
                md.is_nasm = true;
                md.case_insensitive = iequals(w0, "%imacro");
                int nest = 1;
                while (++li < lines.size()) {
                    auto lt = trim_ws(lines[li]);
                    auto lsp = lt.find_first_of(" \t");
                    auto lw = (lsp == std::string_view::npos) ? lt : lt.substr(0, lsp);
                    if (iequals(lw, "%macro") || iequals(lw, "%imacro")) ++nest;
                    else if (iequals(lw, "%endmacro")) {
                        if (--nest == 0) break;
                    }
                    md.body.emplace_back(lines[li]);
                }
                if (!mname.empty()) {
                    std::string mk = md.case_insensitive ? to_lower_ascii(mname) : mname;
                    macros_[mk] = std::move(md);
                }
                return true;
            }
            if (iequals(w0, "%rep")) {
                std::string arg_clean = strip_pp_comment(rest, dialect_);
                int64_t count = 0;
                (void)eval_const_expr(arg_clean, consts_, syntax_, count);
                std::vector<std::string_view> body;
                int nest = 1;
                while (++li < lines.size()) {
                    auto lt = trim_ws(lines[li]);
                    auto lsp = lt.find_first_of(" \t");
                    auto lw = (lsp == std::string_view::npos) ? lt : lt.substr(0, lsp);
                    if (iequals(lw, "%rep")) ++nest;
                    else if (iequals(lw, "%endrep")) {
                        if (--nest == 0) break;
                    }
                    body.push_back(lines[li]);
                }
                if (count > 0) {
                    uint32_t n = static_cast<uint32_t>(std::min<int64_t>(count, kMaxRepeatCount));
                    for (uint32_t k = 0; k < n && bump_step(); ++k) {
                        process_lines(body, depth + 1);
                    }
                }
                return true;
            }
            return false;
        }

        // ---- MASM `name MACRO params` ... `ENDM` / `REPT N` ... `ENDM` ----
        if (dialect_ == Dialect::MasmX86_64) {
            if (iequals(w0, "rept") || iequals(w0, "repeat")) {
                std::string arg_clean = strip_pp_comment(rest, dialect_);
                int64_t count = 0;
                (void)eval_const_expr(arg_clean, consts_, syntax_, count);
                std::vector<std::string_view> body;
                int nest = 1;
                while (++li < lines.size()) {
                    auto lt = trim_ws(lines[li]);
                    auto lsp = lt.find_first_of(" \t");
                    auto lw = (lsp == std::string_view::npos) ? lt : lt.substr(0, lsp);
                    if (iequals(lw, "rept") || iequals(lw, "repeat")) ++nest;
                    else if (iequals(lw, "endm")) {
                        if (--nest == 0) break;
                    }
                    body.push_back(lines[li]);
                }
                if (count > 0) {
                    uint32_t n = static_cast<uint32_t>(std::min<int64_t>(count, kMaxRepeatCount));
                    for (uint32_t k = 0; k < n && bump_step(); ++k) {
                        process_lines(body, depth + 1);
                    }
                }
                return true;
            }
            if (!rest.empty()) {
                auto sp2 = rest.find_first_of(" \t");
                std::string_view w1 = (sp2 == std::string_view::npos) ? rest : rest.substr(0, sp2);
                if (iequals(w1, "macro")) {
                    MacroDef md;
                    md.is_masm = true;
                    md.case_insensitive = true;
                    if (sp2 != std::string_view::npos) {
                        std::string pclean = strip_pp_comment(rest.substr(sp2), dialect_);
                        for (auto p : split_macro_args(pclean)) {
                            if (p.empty()) continue;
                            auto eq = p.find('=');
                            std::string_view pn = (eq == std::string_view::npos) ? p : trim_ws(p.substr(0, eq));
                            std::string_view dv = (eq == std::string_view::npos) ? std::string_view{} : trim_ws(p.substr(eq + 1));
                            if (auto col = pn.find(':'); col != std::string_view::npos) pn = trim_ws(pn.substr(0, col));
                            md.params.emplace_back(pn);
                            md.defaults.emplace_back(dv);
                        }
                    }
                    int nest = 1;
                    while (++li < lines.size()) {
                        auto lt = trim_ws(lines[li]);
                        auto lsp = lt.find_first_of(" \t");
                        auto lw = (lsp == std::string_view::npos) ? lt : lt.substr(0, lsp);
                        if (iequals(lw, "rept") || iequals(lw, "repeat")) {
                            ++nest;
                        } else if (iequals(lw, "endm")) {
                            if (--nest == 0) break;
                        } else if (nest == 1 && iequals(lw, "local") && lsp != std::string_view::npos) {
                            std::string lclean = strip_pp_comment(lt.substr(lsp), dialect_);
                            for (auto loc : split_macro_args(lclean)) {
                                if (!loc.empty()) md.locals.emplace_back(loc);
                            }
                            continue;
                        }
                        md.body.emplace_back(lines[li]);
                    }
                    macros_[key(w0)] = std::move(md);
                    return true;
                }
            }
            return false;
        }

        // ---- armasm64 `MACRO` / `MEND` and `WHILE` / `WEND` ----
        if (dialect_ == Dialect::ArmAsm64) {
            if (iequals(w0, "macro")) {
                MacroDef md;
                md.is_arm = true;
                md.case_insensitive = true;
                std::string mname;
                if (++li < lines.size()) {
                    // Prototype line: `[$label] macroname [$p1, $p2]`
                    std::string proto = strip_pp_comment(lines[li], dialect_);
                    std::string_view pv = trim_ws(proto);
                    if (!pv.empty() && pv.front() == '$') {
                        auto psp = pv.find_first_of(" \t");
                        if (psp != std::string_view::npos) {
                            md.locals.emplace_back(pv.substr(1, psp - 1));
                            pv = trim_ws(pv.substr(psp));
                        }
                    }
                    auto msp = pv.find_first_of(" \t");
                    mname = std::string(msp == std::string_view::npos ? pv : pv.substr(0, msp));
                    if (msp != std::string_view::npos) {
                        for (auto p : split_macro_args(pv.substr(msp))) {
                            p = trim_ws(p);
                            if (!p.empty() && p.front() == '$') p.remove_prefix(1);
                            if (!p.empty()) {
                                md.params.emplace_back(p);
                                md.defaults.emplace_back();
                            }
                        }
                    }
                }
                int nest = 1;
                while (++li < lines.size()) {
                    auto lt = trim_ws(lines[li]);
                    auto lsp = lt.find_first_of(" \t");
                    auto lw = (lsp == std::string_view::npos) ? lt : lt.substr(0, lsp);
                    if (iequals(lw, "macro")) ++nest;
                    else if (iequals(lw, "mend")) {
                        if (--nest == 0) break;
                    }
                    md.body.emplace_back(lines[li]);
                }
                if (!mname.empty()) macros_[key(mname)] = std::move(md);
                return true;
            }
            if (iequals(w0, "while")) {
                std::string cond_expr = strip_pp_comment(rest, dialect_);
                std::vector<std::string_view> body;
                int nest = 1;
                while (++li < lines.size()) {
                    auto lt = trim_ws(lines[li]);
                    auto lsp = lt.find_first_of(" \t");
                    auto lw = (lsp == std::string_view::npos) ? lt : lt.substr(0, lsp);
                    if (iequals(lw, "while")) ++nest;
                    else if (iequals(lw, "wend")) {
                        if (--nest == 0) break;
                    }
                    body.push_back(lines[li]);
                }
                for (uint32_t iter = 0; iter < kMaxRepeatCount && bump_step() && eval_cond(cond_expr); ++iter) {
                    process_lines(body, depth + 1);
                }
                return true;
            }
        }
        return false;
    }

    bool handle_dialect_const(std::string_view t) {
        if (t.empty()) return false;
        auto sp = t.find_first_of(" \t");
        std::string_view w0 = (sp == std::string_view::npos) ? t : t.substr(0, sp);
        std::string_view rest = (sp == std::string_view::npos) ? std::string_view{} : trim_ws(t.substr(sp));

        if (dialect_ == Dialect::GasAttX86_64 || dialect_ == Dialect::GasIntelX86_64 ||
            dialect_ == Dialect::GasAArch64) {
            if (iequals(w0, ".equ") || iequals(w0, ".set")) {
                std::string arg_clean = strip_pp_comment(rest, dialect_, true);
                auto parts = split_macro_args(arg_clean);
                if (parts.size() >= 2) {
                    int64_t iv = 0;
                    if (eval_const_expr(parts[1], consts_, syntax_, iv)) {
                        consts_[key(parts[0])] = iv;
                    }
                }
                return true;
            }
            return false;
        }

        if (dialect_ == Dialect::NasmX86_64) {
            if (iequals(w0, "%define") || iequals(w0, "%idefine")) {
                std::string arg_clean = strip_pp_comment(rest, dialect_);
                parse_single_define(arg_clean, iequals(w0, "%idefine"));
                return true;
            }
            if (iequals(w0, "%assign")) {
                std::string arg_clean = strip_pp_comment(rest, dialect_);
                auto asp = arg_clean.find_first_of(" \t");
                if (asp != std::string::npos) {
                    std::string_view nm = trim_ws(std::string_view(arg_clean).substr(0, asp));
                    std::string_view expr = trim_ws(std::string_view(arg_clean).substr(asp));
                    int64_t iv = 0;
                    if (eval_const_expr(expr, consts_, syntax_, iv)) {
                        consts_[key(nm)] = iv;
                    }
                }
                return true;
            }
            if (iequals(w0, "%undef")) {
                std::string k = key(strip_pp_comment(rest, dialect_));
                consts_.erase(k);
                single_macros_.erase(k);
                return true;
            }
            // `NAME equ EXPR`
            if (!rest.empty()) {
                auto sp2 = rest.find_first_of(" \t");
                std::string_view w1 = (sp2 == std::string_view::npos) ? rest : rest.substr(0, sp2);
                if (iequals(w1, "equ") && sp2 != std::string_view::npos) {
                    std::string expr = strip_pp_comment(rest.substr(sp2), dialect_);
                    int64_t iv = 0;
                    if (eval_const_expr(expr, consts_, syntax_, iv)) {
                        std::string_view nm = w0;
                        if (!nm.empty() && nm.back() == ':') nm.remove_suffix(1);
                        consts_[key(nm)] = iv;
                    }
                    return true;
                }
            }
            return false;
        }

        if (dialect_ == Dialect::MasmX86_64 && !rest.empty()) {
            auto sp2 = rest.find_first_of(" \t");
            std::string_view w1 = (sp2 == std::string_view::npos) ? rest : rest.substr(0, sp2);
            if ((iequals(w1, "equ") || w1 == "=") && sp2 != std::string_view::npos) {
                std::string expr = strip_pp_comment(rest.substr(sp2), dialect_);
                int64_t iv = 0;
                if (eval_const_expr(expr, consts_, syntax_, iv)) {
                    std::string kk = key(w0);
                    consts_[kk] = iv;
                    single_macros_.erase(kk);
                } else {
                    // Text EQU alias (e.g. `ARG1 EQU rcx`)
                    std::string_view ev = trim_ws(expr);
                    if (ev.size() >= 2 && ev.front() == '<' && ev.back() == '>') {
                        ev = ev.substr(1, ev.size() - 2);
                    }
                    std::string kk = key(w0);
                    consts_.erase(kk);
                    single_macros_[kk] = SingleLineMacro{{}, std::string(ev), false, true};
                }
                return true;
            }
            if (iequals(w1, "textequ") && sp2 != std::string_view::npos) {
                std::string expr = strip_pp_comment(rest.substr(sp2), dialect_);
                std::string_view ev = trim_ws(expr);
                if (ev.size() >= 2 && ev.front() == '<' && ev.back() == '>') {
                    ev = ev.substr(1, ev.size() - 2);
                }
                std::string kk = key(w0);
                consts_.erase(kk);
                single_macros_[kk] = SingleLineMacro{{}, std::string(ev), false, true};
                return true;
            }
            return false;
        }

        if (dialect_ == Dialect::ArmAsm64 && !rest.empty()) {
            auto sp2 = rest.find_first_of(" \t");
            std::string_view w1 = (sp2 == std::string_view::npos) ? rest : rest.substr(0, sp2);
            if ((iequals(w1, "equ") || iequals(w1, "seta")) && sp2 != std::string_view::npos) {
                std::string expr = strip_pp_comment(rest.substr(sp2), dialect_);
                int64_t iv = 0;
                if (eval_const_expr(expr, consts_, syntax_, iv)) {
                    consts_[key(w0)] = iv;
                }
                return true;
            }
        }
        return false;
    }

    Dialect dialect_;
    ExprSyntax syntax_;
    bool ci_;
    StringMap<int64_t> consts_;
    StringMap<SingleLineMacro> single_macros_;
    StringMap<MacroDef> macros_;
    std::vector<CondFrame> cond_stack_;
    std::vector<std::string> include_dirs_;
    std::vector<std::filesystem::path> cur_dir_stack_;
    std::deque<std::string> included_bufs_;
    std::string out_;
    uint64_t unique_counter_ = 0;
    uint64_t macros_expanded_ = 0;
    uint64_t steps_ = 0;
    std::size_t total_included_bytes_ = 0;
    uint32_t include_depth_ = 0;
    uint32_t out_lines_ = 0;
    bool truncated_ = false;
};

}  // namespace

bool eval_const_expr(std::string_view expr, const StringMap<int64_t>& consts, ExprSyntax syntax,
                     int64_t& out) noexcept {
    ConstExprParser p(expr, consts, syntax);
    return p.parse(out);
}

PreprocessResult preprocess_source(std::string_view src, Dialect dialect,
                                   const TranslateOptions& opts) {
    if (!has_preprocess_triggers(src, dialect, opts)) {
        PreprocessResult res;
        res.text = src;
        return res;
    }
    Preprocessor pp(dialect, opts);
    return pp.run(src);
}

}  // namespace aw::asm2aw
