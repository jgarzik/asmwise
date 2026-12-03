#include "asm2aw/translator.hpp"

#include "aarch64_isa.hpp"
#include "aarch64_regs.hpp"

#include <algorithm>
#include <unordered_set>

namespace aw::asm2aw {

namespace {

bool is_digit(char c) noexcept { return c >= '0' && c <= '9'; }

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

bool is_arm_base_reg(std::string_view r) noexcept {
    auto pr = gen::aarch64::parse_reg(r);
    if (!pr.has_value()) return false;
    const auto& info = gen::aarch64::reg_info(*pr);
    return info.bits == 64 &&
           (info.bank == gen::aarch64::RegBank::Gpr || info.bank == gen::aarch64::RegBank::Sp);
}

std::string strip_aarch64_comments(std::string_view line, bool& in_block_comment) {
    // Skip C preprocessor lines (`#include`, `#define`, `#ifdef`, etc.)
    auto trimmed = trim_ws(line);
    if (!in_block_comment && !trimmed.empty() && trimmed.front() == '#') {
        return {};
    }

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
            if (c == '\\' && i + 1 < line.size()) out.push_back(line[++i]);
            else if (c == '"') in_str = false;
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
        out.push_back(c);
    }
    return out;
}

std::vector<std::string_view> split_stmts(std::string_view s) {
    std::vector<std::string_view> out;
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
    return out;
}

std::vector<std::string_view> split_ops(std::string_view s) {
    std::vector<std::string_view> out;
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
    return out;
}

std::string normalize_arm_reg(std::string_view raw) {
    std::string r = to_lower_ascii(trim_ws(raw));
    if (r == "lr") return "x30";
    if (r == "fp") return "x29";
    return r;
}

bool is_arm_branch(std::string_view m) noexcept {
    return m == "b" || m == "bl" || m == "cbz" || m == "cbnz" || m.starts_with("b.");
}

std::string normalize_arm_mnemonic(std::string_view raw_mn, bool& normalized) {
    std::string m = to_lower_ascii(raw_mn);
    // `beq` -> `b.eq`, `bne` -> `b.ne`, etc.
    static constexpr std::pair<std::string_view, std::string_view> kCondAliases[] = {
        {"beq", "b.eq"}, {"bne", "b.ne"}, {"bcs", "b.cs"}, {"bhs", "b.hs"},
        {"bcc", "b.cc"}, {"blo", "b.lo"}, {"bmi", "b.mi"}, {"bpl", "b.pl"},
        {"bvs", "b.vs"}, {"bvc", "b.vc"}, {"bhi", "b.hi"}, {"bls", "b.ls"},
        {"bge", "b.ge"}, {"blt", "b.lt"}, {"bgt", "b.gt"}, {"ble", "b.le"},
    };
    for (const auto& [alias, canon] : kCondAliases) {
        if (m == alias) {
            normalized = true;
            return std::string(canon);
        }
    }
    return m;
}

class GasAArch64Parser final : public DialectParser {
public:
    void parse(std::string_view src, AsmModule& mod, TranslateStats& stats,
               std::vector<std::string>& warnings) override {
        mod.arch = Arch::AArch64;
        mod.detected_dialect = Dialect::GasAArch64;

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
            std::string cleaned = strip_aarch64_comments(raw_line, in_block_comment);
            auto stmts = split_stmts(cleaned);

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
                        bool start_new = (!cur_fn) || globals.contains(std::string(lbl)) ||
                                         func_syms.contains(std::string(lbl));
                        if (start_new) {
                            ensure_fn(std::string(lbl), globals.contains(std::string(lbl)));
                        } else {
                            AsmLabel al;
                            al.name = std::string(lbl);
                            cur_fn->items.push_back(AsmItem{std::move(al)});
                            ++stats.labels_emitted;
                        }
                    }
                }

                if (stmt.empty()) continue;

                // Directives
                if (stmt.front() == '.') {
                    auto sp = stmt.find_first_of(" \t");
                    std::string dir = to_lower_ascii(sp == std::string_view::npos ? stmt : stmt.substr(0, sp));
                    std::string_view arg = (sp == std::string_view::npos) ? std::string_view{} : trim_ws(stmt.substr(sp));

                    if (dir == ".text") {
                        in_text = true;
                    } else if (dir == ".data" || dir == ".rodata" || dir == ".bss") {
                        in_text = false;
                    } else if (dir == ".section") {
                        std::string arg_lo = to_lower_ascii(arg);
                        in_text = (arg_lo.find(".text") != std::string::npos ||
                                   arg_lo.find("__text") != std::string::npos);
                    } else if (dir == ".globl" || dir == ".global") {
                        for (auto sym : split_ops(arg)) {
                            sym = trim_ws(sym);
                            if (!sym.empty()) {
                                globals.insert(std::string(sym));
                                for (auto& f : mod.functions) {
                                    if (f.name == sym) f.is_global = true;
                                }
                            }
                        }
                    } else if (dir == ".type") {
                        auto parts = split_ops(arg);
                        if (parts.size() >= 2 && to_lower_ascii(parts[1]).find("function") != std::string::npos) {
                            func_syms.insert(std::string(parts[0]));
                        }
                    }
                    ++stats.directives_skipped;
                    continue;
                }

                if (!in_text) continue;
                if (!cur_fn) ensure_fn("_asm_entry", false);

                auto sp = stmt.find_first_of(" \t");
                std::string_view raw_mn = (sp == std::string_view::npos) ? stmt : stmt.substr(0, sp);
                std::string_view rest = (sp == std::string_view::npos) ? std::string_view{} : trim_ws(stmt.substr(sp));

                AsmInst inst;
                inst.raw_line = std::string(stmt);
                inst.mnemonic = normalize_arm_mnemonic(raw_mn, inst.normalized);

                // Special barrier syntax: `dmb ish` -> `dmb_ish`, `dsb sy` -> `dsb_sy`
                if (inst.mnemonic == "dmb" && to_lower_ascii(rest) == "ish") {
                    inst.mnemonic = "dmb_ish";
                    inst.normalized = true;
                    cur_fn->items.push_back(AsmItem{std::move(inst)});
                    continue;
                }
                if (inst.mnemonic == "dsb" && to_lower_ascii(rest) == "sy") {
                    inst.mnemonic = "dsb_sy";
                    inst.normalized = true;
                    cur_fn->items.push_back(AsmItem{std::move(inst)});
                    continue;
                }

                auto raw_ops = rest.empty() ? std::vector<std::string_view>{} : split_ops(rest);
                bool branch = is_arm_branch(inst.mnemonic);
                bool ok = true;
                std::string err;

                for (std::size_t oi = 0; oi < raw_ops.size(); ++oi) {
                    std::string_view rop = trim_ws(raw_ops[oi]);
                    if (rop.empty()) { ok = false; err = "empty operand"; break; }

                    // Memory operand: `[base]` / `[base, #off]` / `[base, #off]!` / `[base], #off`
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
                        auto parts = split_ops(inner);
                        if (parts.empty() || parts.size() > 2) {
                            ok = false; err = "unsupported memory operand form"; break;
                        }
                        std::string breg = normalize_arm_reg(parts[0]);
                        if (!is_arm_base_reg(breg)) {
                            ok = false; err = "unsupported base reg '" + breg + "'"; break;
                        }
                        mem.base = std::move(breg);
                        if (parts.size() == 2) {
                            auto off_s = trim_ws(parts[1]);
                            if (!off_s.empty() && off_s.front() == '#') off_s = trim_ws(off_s.substr(1));
                            int64_t d = 0;
                            if (!parse_int_literal(off_s, d)) {
                                ok = false; err = "register/complex offset unsupported"; break;
                            }
                            mem.disp = d;
                        }
                        // Check if next operand is post-index `#imm` (e.g. `ldp x29, x30, [sp], #16`)
                        if (!mem.pre_index && parts.size() == 1 && oi + 1 < raw_ops.size()) {
                            auto next_op = trim_ws(raw_ops[oi + 1]);
                            if (!next_op.empty() && next_op.front() == '#') {
                                int64_t pd = 0;
                                if (parse_int_literal(trim_ws(next_op.substr(1)), pd)) {
                                    mem.post_index = true;
                                    mem.post_imm = pd;
                                    mem.disp = pd;
                                    ++oi;
                                }
                            }
                        }
                        inst.ops.push_back(std::move(mem));
                        continue;
                    }

                    // Shift operand: `lsl #12`, `lsr #3`, `asr #1`
                    {
                        auto ssp = rop.find_first_of(" \t");
                        if (ssp != std::string_view::npos) {
                            std::string sk = to_lower_ascii(rop.substr(0, ssp));
                            if (sk == "lsl" || sk == "lsr" || sk == "asr") {
                                auto amt_s = trim_ws(rop.substr(ssp));
                                if (!amt_s.empty() && amt_s.front() == '#') amt_s = trim_ws(amt_s.substr(1));
                                int64_t amt = 0;
                                if (!parse_int_literal(amt_s, amt)) {
                                    ok = false; err = "invalid shift amount"; break;
                                }
                                inst.ops.push_back(ShiftOp{std::move(sk), amt});
                                continue;
                            }
                        }
                    }

                    // Immediate `#val` or `:lo12:sym`
                    if (rop.front() == '#') {
                        auto im_s = trim_ws(rop.substr(1));
                        int64_t iv = 0;
                        if (parse_int_literal(im_s, iv)) {
                            inst.ops.push_back(ImmOp{iv, {}, true});
                            continue;
                        }
                        ok = false; err = "unsupported immediate expression"; break;
                    }
                    if (rop.starts_with(":lo12:")) {
                        auto sym = trim_ws(rop.substr(6));
                        if (!is_valid_asm_symbol(sym)) {
                            ok = false; err = "invalid :lo12: symbol"; break;
                        }
                        inst.ops.push_back(ImmOp{0, std::string(sym), false});
                        continue;
                    }
                    if (rop.starts_with(":pg_hi21:")) {
                        auto sym = trim_ws(rop.substr(9));
                        if (!is_valid_asm_symbol(sym)) {
                            ok = false; err = "invalid :pg_hi21: symbol"; break;
                        }
                        LabelOp lop;
                        lop.name = std::string(sym);
                        lop.is_local = (sym.front() == '.');
                        inst.ops.push_back(std::move(lop));
                        continue;
                    }

                    // Register?
                    std::string rname = normalize_arm_reg(rop);
                    if (gen::aarch64::parse_reg(rname).has_value()) {
                        inst.ops.push_back(RegOp{std::move(rname)});
                        continue;
                    }

                    // Branch target or adrp/adr symbol (including numeric `1f`/`1b`)
                    if (branch || inst.mnemonic == "adrp" || inst.mnemonic == "adr") {
                        uint32_t num = 0;
                        bool is_fwd = false;
                        if (is_numeric_label_ref(rop, num, is_fwd)) {
                            LabelOp lop;
                            lop.is_local = true;
                            lop.is_num_fwd = is_fwd;
                            lop.is_num_bwd = !is_fwd;
                            lop.num_label = num;
                            inst.ops.push_back(std::move(lop));
                            continue;
                        }
                        if (!is_valid_asm_symbol(rop)) {
                            ok = false;
                            err = "invalid branch/symbol target '" + std::string(rop) + "'";
                            break;
                        }
                        LabelOp lop;
                        lop.name = std::string(rop);
                        lop.is_local = (rop.front() == '.');
                        inst.ops.push_back(std::move(lop));
                        continue;
                    }

                    // Bare integer immediate (some GAS AArch64 omits '#')
                    int64_t iv = 0;
                    if (parse_int_literal(rop, iv)) {
                        inst.ops.push_back(ImmOp{iv, {}, true});
                        continue;
                    }

                    ok = false;
                    err = "unsupported operand '" + std::string(rop) + "'";
                    break;
                }

                // `stp`/`ldp` with pre/post index stay `stp`/`ldp` in .aw (encoder dispatches automatically)

                // `ret x30` -> `ret`
                if (ok && inst.mnemonic == "ret" && inst.ops.size() == 1) {
                    if (auto* r = std::get_if<RegOp>(&inst.ops[0]); r && r->name == "x30") {
                        inst.ops.clear();
                        inst.normalized = true;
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
};

}  // namespace

std::unique_ptr<DialectParser> make_gas_aarch64_parser() {
    return std::make_unique<GasAArch64Parser>();
}

}  // namespace aw::asm2aw
