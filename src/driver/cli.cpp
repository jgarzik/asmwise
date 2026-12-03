#include "driver/cli.hpp"

#include "arch/aarch64/encode.hpp"
#include "arch/x86_64/encode.hpp"
#include "asm2aw/translator.hpp"
#include "core/diag.hpp"
#include "core/intern.hpp"
#include "core/overloaded.hpp"
#include "frontend/lexer.hpp"
#include "frontend/loader.hpp"
#include "frontend/parser.hpp"
#include "mir/cfg.hpp"
#include "mir/layout.hpp"
#include "mir/lint_passes.hpp"
#include "mir/lower.hpp"
#include "mir/opt_passes.hpp"
#include "mir/pass_manager.hpp"
#include "mir/regalloc.hpp"
#include "mir/verify_context.hpp"
#include "mir/verify_flags.hpp"
#include "mir/verify_liveness.hpp"
#include "mir/verify_locks.hpp"
#include "mir/verify_ownership.hpp"
#include "mir/verify_refine.hpp"
#include "mir/verify_results.hpp"
#include "mir/verify_stack.hpp"
#include "obj/llvm_writer.hpp"
#include "sema/comptime.hpp"
#include "sema/resolver.hpp"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <sstream>

#if defined(_WIN32)
#include <io.h>
#else
#include <unistd.h>
#endif

namespace aw::driver {

namespace {

constexpr const char* kAsmwiseVersion = "asmwise 0.1.0 (x86_64/aarch64 native assembler; GNU/macOS as compatible)";

bool stdin_is_tty() noexcept {
#if defined(_WIN32)
    return _isatty(_fileno(stdin)) != 0;
#else
    return isatty(STDIN_FILENO) != 0;
#endif
}

void print_usage() {
    std::printf(
        "asmwise — strongly typed, statically verified native assembler (x86-64 & aarch64)\n\n"
        "Usage: asmwise [options] <input.aw | input.s | -> [input2.s ...]\n\n"
        "Options:\n"
        "  --target <triple>     Target: x86_64-linux-elf | aarch64-linux-elf |\n"
        "                                x86_64-macos-macho | aarch64-macos-macho |\n"
        "                                x86_64-windows-coff | aarch64-windows-coff\n"
        "  -arch <arch>          macOS as-style arch override: x86_64 | arm64 | aarch64\n"
        "  --64                  Assemble 64-bit code (GNU as compatibility; --32 rejected)\n"
        "  -o, --output <file>   Output object file path (default: <input>.o, or a.out for stdin/as)\n"
        "  -I, --include <dir>   Add module / preprocessor include search directory\n"
        "  -x, --dialect <d>     Force assembly input dialect via asm2aw (auto|gas-att|gas-intel|\n"
        "                        gas-aarch64|nasm|masm|armasm64); auto-enabled for .s/.S/.asm/.nasm\n"
        "  -msyntax=<att|intel>  GAS syntax hint: att | intel\n"
        "  --defsym SYM=VAL      Define preprocessor symbol/constant (GNU as compatibility)\n"
        "  -DNAME[=VAL], -UNAME  Define / undefine preprocessor macro for translated inputs\n"
        "  -O1, --optimize       Enable opt-in safe optimizer passes (-O0 disables)\n"
        "  -g, --gdwarf-5        Emit DWARF v5 / SEH / compact unwind info (default)\n"
        "  -g0, --no-debug       Disable DWARF v5 / SEH / compact unwind emission\n"
        "  -W, --no-warn         Suppress assembler warnings (--warn re-enables)\n"
        "  --fatal-warnings      Treat any assembler warning as a fatal error\n"
        "  --check               Run frontend + static verifiers only (no object output)\n"
        "  --check-syntax        Run lexer + parser syntax check only (no sema/imports)\n"
        "  --emit-asm            Print lowered textual assembly to stdout\n"
        "  --dump-ast            Print parsed AST to stdout\n"
        "  --dump-hir            Print resolved HIR to stdout\n"
        "  --dump-mir            Print MIR to stdout\n"
        "  --dump-cfg            Print CFG edges to stdout\n"
        "  --encode-hex <inst>   Encode a single instruction and print hex bytes\n"
        "  -v, -V, --version     Print version information\n"
        "  -h, --help            Show this help message\n"
        "\nBenign GNU/macOS `as` compatibility flags (--noexecstack, -march=*, -mcpu=*,\n"
        "-mtune=*, -L, -f, -R, -K, -Qy/-Qn, -n, --compress-debug-sections*, etc.) are\n"
        "accepted so `AS=asmwise` works as a drop-in system assembler.\n");
}

bool read_path_or_stdin(const std::string& path, std::string& out) {
    if (path == "-") {
        std::ostringstream ss;
        ss << std::cin.rdbuf();
        out = std::move(ss).str();
        return !std::cin.bad();
    }
    std::error_code ec;
    if (std::filesystem::is_directory(path, ec)) return false;
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs) return false;
    auto sz = ifs.tellg();
    constexpr std::streamoff kMaxInputBytes = static_cast<std::streamoff>(256ull * 1024ull * 1024ull);
    if (sz != std::streampos(-1) && static_cast<std::streamoff>(sz) > kMaxInputBytes) return false;
    if (sz > 0) {
        out.resize(static_cast<std::size_t>(sz));
        ifs.seekg(0, std::ios::beg);
        ifs.read(out.data(), sz);
        out.resize(static_cast<std::size_t>(ifs.gcount()));
        return !ifs.bad();
    }
    ifs.clear();
    ifs.seekg(0, std::ios::beg);
    std::ostringstream ss;
    ss << ifs.rdbuf();
    out = std::move(ss).str();
    return !ifs.bad();
}

bool has_foreign_asm_ext(const std::string& path) noexcept {
    if (path == "-") return false;
    auto dot = path.rfind('.');
    if (dot == std::string::npos) return false;
    std::string ext = asm2aw::to_lower_ascii(std::string_view(path).substr(dot));
    return ext == ".s" || ext == ".asm" || ext == ".nasm" || ext == ".yasm";
}

bool has_aw_ext(const std::string& path) noexcept {
    if (path == "-") return false;
    auto dot = path.rfind('.');
    if (dot == std::string::npos) return false;
    return asm2aw::to_lower_ascii(std::string_view(path).substr(dot)) == ".aw";
}

bool looks_like_aw_source(std::string_view src) noexcept {
    std::string_view head = src.substr(0, std::min<std::size_t>(src.size(), 4096));
    std::size_t pos = 0;
    bool in_blk = false;
    while (pos < head.size()) {
        std::size_t nl = head.find('\n', pos);
        std::string_view line = (nl == std::string_view::npos) ? head.substr(pos) : head.substr(pos, nl - pos);
        pos = (nl == std::string_view::npos) ? head.size() : nl + 1;
        line = asm2aw::trim_ws(line);
        if (line.empty()) continue;
        if (in_blk) {
            if (auto end = line.find("*/"); end != std::string_view::npos) {
                in_blk = false;
                line = asm2aw::trim_ws(line.substr(end + 2));
                if (line.empty()) continue;
            } else {
                continue;
            }
        }
        if (line.starts_with("/*")) {
            if (auto end = line.find("*/", 2); end != std::string_view::npos) {
                line = asm2aw::trim_ws(line.substr(end + 2));
                if (line.empty()) continue;
            } else {
                in_blk = true;
                continue;
            }
        }
        if (line.starts_with("//") || line.starts_with(";")) continue;

        auto sp = line.find_first_of(" \t");
        std::string_view w0 = (sp == std::string_view::npos) ? line : line.substr(0, sp);
        std::string_view rest = (sp == std::string_view::npos) ? std::string_view{} : asm2aw::trim_ws(line.substr(sp + 1));
        if (w0 == "pub") {
            auto sp2 = rest.find_first_of(" \t");
            std::string_view w1 = (sp2 == std::string_view::npos) ? rest : rest.substr(0, sp2);
            return w1 == "fn" || w1 == "struct" || w1 == "union" || w1 == "enum" ||
                   w1 == "bitstruct" || w1 == "static" || w1 == "const" || w1 == "macro" ||
                   w1 == "context" || w1 == "handler";
        }
        if (w0 == "extern") {
            return rest.starts_with("fn ") || rest.starts_with("fn\t");
        }
        if (w0 == "import") {
            // `.aw` imports are quoted (`import "foo.aw"`); armasm64 `IMPORT sym` is unquoted
            return !rest.empty() && rest.front() == '"';
        }
        if (w0 == "macro") {
            // `.aw` macros have `macro name(...)`; armasm64 `MACRO` has no params on the header line
            return rest.find('(') != std::string_view::npos;
        }
        return w0 == "fn" || w0 == "struct" || w0 == "union" || w0 == "enum" ||
               w0 == "bitstruct" || w0 == "static" || w0 == "const" || w0 == "context" ||
               w0 == "handler" || w0 == "static_assert" || w0 == "comptime" || w0 == "module";
    }
    return true;
}

bool is_valid_macro_ident(std::string_view name) noexcept {
    if (name.empty()) return false;
    auto is_start = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
    };
    if (!is_start(name.front())) return false;
    for (char c : name) {
        if (!is_start(c) && !(c >= '0' && c <= '9')) return false;
    }
    return true;
}

bool parse_def_pair(std::string_view def, std::vector<std::pair<std::string, std::string>>& out,
                    std::vector<std::string>& undefines) {
    if (def.empty()) return false;
    auto eq = def.find('=');
    std::string name = (eq == std::string_view::npos) ? std::string(def) : std::string(def.substr(0, eq));
    std::string val = (eq == std::string_view::npos) ? std::string("1") : std::string(def.substr(eq + 1));
    if (!is_valid_macro_ident(name)) return false;
    std::erase(undefines, name);
    out.emplace_back(std::move(name), std::move(val));
    return true;
}

bool is_benign_as_compat_flag(std::string_view arg) noexcept {
    return arg == "--noexecstack" || arg == "--execstack" || arg == "--keep-locals" ||
           arg == "--strip-local-absolute" || arg == "--reduce-memory-overheads" ||
           arg == "--nocompress-debug-sections" || arg == "--compress-debug-sections" ||
           arg.starts_with("--compress-debug-sections=") ||
           arg.starts_with("--hash-size=") || arg.starts_with("--size-check=") ||
           arg.starts_with("--elf-stt-common=") ||
           arg.starts_with("--generate-missing-build-notes=") ||
           arg.starts_with("--MD=") || arg.starts_with("-MD=") ||
           arg == "--gsframe" || arg == "--no-gsframe" ||
           arg == "--statistics" || arg == "--traditional-format" ||
           arg == "-Qy" || arg == "-Qn" || arg == "-Q" ||
           arg == "-L" || arg == "-f" || arg == "-R" || arg == "-K" ||
           arg == "-n" || arg == "-Z" || arg == "-static" || arg == "-dynamic" ||
           arg == "-gused" || arg == "-gfull" ||
           arg == "-mmnemonic=att" || arg == "-mmnemonic=intel" ||
           arg == "-mnaked-reg" || arg == "-mregnames" ||
           arg.starts_with("-march=") || arg.starts_with("-mcpu=") || arg.starts_with("-mtune=") ||
           arg.starts_with("-mimplicit-it=") || arg.starts_with("-meabi=") ||
           arg.starts_with("-mfpu=") || arg.starts_with("-mfloat-abi=") ||
           arg.starts_with("-mrelax-relocations=") || arg.starts_with("-mmacosx-version-min=") ||
           arg == "-a" || arg.starts_with("-al") || arg.starts_with("-ad") ||
           arg.starts_with("-as") || arg.starts_with("-ah") || arg.starts_with("-an") ||
           arg.starts_with("-ac") || arg.starts_with("-ag") || arg.starts_with("-am") ||
           arg.starts_with("-a=");
}

std::string bytes_to_hex(std::span<const uint8_t> bytes) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (uint8_t b : bytes) {
        out.push_back(kHex[b >> 4]);
        out.push_back(kHex[b & 0xF]);
    }
    return out;
}

// Helper for single-instruction --encode-hex differential testing.
template <arch::TargetArch Arch>
int encode_single_line(std::string_view line) {
    SourceManager sm;
    DiagEngine diag;
    std::string wrapped = std::format("fn _t() {{\n    {}\n}}\n", line);
    FileId fid = sm.add_file("<encode>", wrapped);
    fe::Lexer lex(sm, fid, diag);
    auto toks = lex.tokenize();
    fe::AstContext ast;
    fe::Parser parser(toks, ast, diag);
    parser.parse_file(ast.root_decls);
    if (diag.has_errors() || ast.root_decls.empty()) {
        std::fprintf(stderr, "%s", diag.render_all(sm).c_str());
        return 1;
    }
    auto* fn = std::get_if<fe::FnDecl>(&ast.decls[ast.root_decls[0]].kind);
    if (!fn) return 1;
    auto stmts = ast.stmt_lists.get(fn->body);
    if (stmts.empty()) return 1;
    auto* is = std::get_if<fe::InstStmt>(&ast.stmts[stmts[0]].kind);
    if (!is) return 1;

    mir::MirInst<Arch> mi;
    mi.mnemonic = is->mnemonic;
    mi.span = ast.stmts[stmts[0]].span;

    auto eval_simple_int = [&](auto&& self, fe::ExprId eid) -> std::optional<int64_t> {
        if (!eid.is_valid()) return std::nullopt;
        const auto& en = ast.exprs[eid];
        if (auto* iv = std::get_if<fe::IntLitExpr>(&en.kind)) return static_cast<int64_t>(iv->value);
        if (auto* un = std::get_if<fe::UnaryExpr>(&en.kind); un && un->op == fe::UnaryOp::Neg) {
            auto v = self(self, un->operand);
            return v ? std::optional<int64_t>(-*v) : std::nullopt;
        }
        return std::nullopt;
    };

    for (fe::OperandId oid : ast.operand_lists.get(is->operands)) {
        if (mi.ops.size() >= mir::SmallOps<mir::MirOperand<Arch>, 4>::kCapacity) {
            diag.error(gen::diag_id(gen::DiagCode::E0700), is->operands.count > 0 ? ast.operands[oid].span : SourceSpan{},
                       std::format("instruction '{}' has too many operands (max {})",
                                   mi.mnemonic,
                                   mir::SmallOps<mir::MirOperand<Arch>, 4>::kCapacity));
            std::fprintf(stderr, "%s", diag.render_all(sm).c_str());
            return 1;
        }
        const auto& op = ast.operands[oid];
        match(
            op.kind,
            [&](const fe::RegOrSymOp& r) {
                if (auto pr = Arch::parse_reg(r.name)) {
                    mi.ops.push_back(mir::PhysRegOp<Arch>{*pr});
                } else {
                    mi.ops.push_back(mir::LabelOp{r.name, mir::BlockId::invalid()});
                }
            },
            [&](const fe::ImmOp& im) {
                if (auto v = eval_simple_int(eval_simple_int, im.expr)) {
                    mi.ops.push_back(mir::ImmOp{*v, {}});
                } else if (auto* id = std::get_if<fe::IdentExpr>(&ast.exprs[im.expr].kind)) {
                    mi.ops.push_back(mir::ImmOp{0, id->name});
                }
            },
            [&](const fe::LabelOp& l) {
                mi.ops.push_back(mir::LabelOp{l.name, mir::BlockId::invalid()});
            },
            [&](const fe::ShiftOp& sh) {
                uint8_t k = (sh.kind == "lsr") ? 1 : (sh.kind == "asr" ? 2 : 0);
                uint8_t amt = static_cast<uint8_t>(eval_simple_int(eval_simple_int, sh.amount).value_or(0));
                mi.ops.push_back(mir::ShiftOp{k, amt});
            },
            [&](const fe::MemOp& m) {
                mir::MemOp<Arch> mm;
                if (m.width == fe::MemWidthHint::Byte) mm.width_bytes = 1;
                else if (m.width == fe::MemWidthHint::Word) mm.width_bytes = 2;
                else if (m.width == fe::MemWidthHint::Dword) mm.width_bytes = 4;
                else if (m.width == fe::MemWidthHint::Qword) mm.width_bytes = 8;
                mm.pre_index = m.pre_index;
                mm.post_index = m.post_index;
                if (m.post_index && m.post_imm.is_valid()) {
                    mm.disp = eval_simple_int(eval_simple_int, m.post_imm).value_or(0);
                }
                // Flatten additive terms of `[base + idx*scale + disp]`
                auto parse_addr = [&](auto&& self, fe::ExprId eid, int64_t sign) -> void {
                    if (!eid.is_valid()) return;
                    const auto& en = ast.exprs[eid];
                    if (auto* b = std::get_if<fe::BinaryExpr>(&en.kind)) {
                        if (b->op == fe::BinaryOp::Add) {
                            self(self, b->lhs, sign);
                            self(self, b->rhs, sign);
                            return;
                        }
                        if (b->op == fe::BinaryOp::Sub) {
                            self(self, b->lhs, sign);
                            self(self, b->rhs, -sign);
                            return;
                        }
                        if (b->op == fe::BinaryOp::Mul) {
                            auto* lid = std::get_if<fe::IdentExpr>(&ast.exprs[b->lhs].kind);
                            auto rv = eval_simple_int(eval_simple_int, b->rhs);
                            if (lid && rv) {
                                if (auto r = Arch::parse_reg(lid->name)) {
                                    mm.index = *r;
                                    mm.scale = static_cast<uint8_t>(*rv);
                                    return;
                                }
                            }
                        }
                    }
                    if (auto v = eval_simple_int(eval_simple_int, eid)) {
                        mm.disp += sign * (*v);
                        return;
                    }
                    if (auto* id = std::get_if<fe::IdentExpr>(&en.kind)) {
                        if (id->name == "rip") {
                            mm.rip_rel = true;
                        } else if (auto r = Arch::parse_reg(id->name)) {
                            if (!mm.base.has_value()) mm.base = *r;
                            else { mm.index = *r; mm.scale = 1; }
                        } else {
                            mm.symbol = id->name;
                        }
                    }
                };
                parse_addr(parse_addr, m.addr, 1);
                mi.ops.push_back(std::move(mm));
            });
    }

    if constexpr (std::is_same_v<Arch, arch::X86_64>) {
        auto enc = arch::x86_64::encode_inst(mi, diag);
        if (!enc.has_value()) {
            std::fprintf(stderr, "%s", diag.render_all(sm).c_str());
            return 1;
        }
        std::printf("%s\n", bytes_to_hex(enc->bytes).c_str());
    } else {
        auto enc = arch::aarch64::encode_inst(mi, diag);
        if (!enc.has_value()) {
            std::fprintf(stderr, "%s", diag.render_all(sm).c_str());
            return 1;
        }
        std::printf("%s\n", bytes_to_hex(enc->bytes).c_str());
    }
    return 0;
}

}  // namespace

int run_cli(int argc, char** argv) {
    CliOptions opts;
    if (argc > 0 && argv[0] != nullptr) {
        std::string prog = std::filesystem::path(argv[0]).filename().string();
        std::string prog_lo = asm2aw::to_lower_ascii(prog);
        if (prog_lo == "as" || prog_lo == "as.exe") {
            opts.invoked_as_as = true;
        }
    }

    auto consume_opt_val = [&](int& i, std::string_view arg, std::string_view eq_prefix,
                               std::string_view& val_out) -> bool {
        if (!eq_prefix.empty() && arg.starts_with(eq_prefix)) {
            val_out = arg.substr(eq_prefix.size());
            return true;
        }
        if (i + 1 >= argc) return false;
        val_out = argv[++i];
        return true;
    };

    bool version_exit_immediate = false;
    bool after_dashdash = false;
    for (int i = 1; i < argc; ++i) {
        std::string_view arg = argv[i];
        if (after_dashdash) {
            opts.input_paths.emplace_back(arg);
            continue;
        }
        if (arg == "--") {
            after_dashdash = true;
        } else if (arg == "-") {
            opts.input_paths.emplace_back("-");
        } else if (arg == "-h" || arg == "--help") {
            opts.show_help = true;
        } else if (arg == "--version") {
            opts.print_version = true;
            version_exit_immediate = true;
        } else if (arg == "-v" || arg == "-V" || arg == "-version") {
            opts.print_version = true;
        } else if (arg == "--target" || arg.starts_with("--target=")) {
            std::string_view val;
            if (!consume_opt_val(i, arg, "--target=", val)) {
                std::fprintf(stderr, "error: missing argument for --target\n");
                return 2;
            }
            auto t = TargetTriple::parse(val);
            if (!t.has_value()) {
                std::fprintf(stderr, "error: unknown target triple '%.*s'\n",
                             static_cast<int>(val.size()), val.data());
                return 2;
            }
            opts.target = *t;
            opts.target_explicit = true;
        } else if (arg == "-arch" || arg.starts_with("-arch=")) {
            std::string_view val;
            if (!consume_opt_val(i, arg, "-arch=", val)) {
                std::fprintf(stderr, "error: missing argument for -arch\n");
                return 2;
            }
            if (val == "x86_64" || val == "x86_64h") {
                opts.target.arch = gen::ArchKind::X86_64;
                opts.target.default_abi =
                    (opts.target.os == "windows") ? gen::AbiKind::win64 : gen::AbiKind::sysv64;
                opts.target_explicit = true;
            } else if (val == "arm64" || val == "arm64e" || val == "aarch64") {
                opts.target.arch = gen::ArchKind::AArch64;
                opts.target.default_abi = (opts.target.os == "macos")
                                              ? gen::AbiKind::apple_arm64
                                              : ((opts.target.os == "windows") ? gen::AbiKind::win_arm64
                                                                               : gen::AbiKind::aapcs64);
                opts.target_explicit = true;
            } else {
                std::fprintf(stderr, "error: unsupported architecture '%.*s' (supported: x86_64, arm64/aarch64)\n",
                             static_cast<int>(val.size()), val.data());
                return 2;
            }
        } else if (arg == "--64") {
            // 64-bit is always active
        } else if (arg == "--32" || arg == "--x32") {
            std::fprintf(stderr, "error: asmwise only supports 64-bit targets (x86_64, aarch64); '%.*s' is unsupported\n",
                         static_cast<int>(arg.size()), arg.data());
            return 2;
        } else if (arg == "-o" || arg == "--output" || arg.starts_with("--output=")) {
            std::string_view val;
            if (!consume_opt_val(i, arg, "--output=", val) || val.empty()) {
                std::fprintf(stderr, "error: missing argument for -o\n");
                return 2;
            }
            opts.output_path = std::string(val);
        } else if (arg.size() > 2 && arg.starts_with("-o")) {
            opts.output_path = std::string(arg.substr(2));
        } else if (arg == "-I" || arg == "--include" || arg.starts_with("--include=")) {
            std::string_view val;
            if (!consume_opt_val(i, arg, "--include=", val) || val.empty()) {
                std::fprintf(stderr, "error: missing argument for -I\n");
                return 2;
            }
            opts.include_dirs.emplace_back(val);
        } else if (arg.size() > 2 && arg.starts_with("-I")) {
            opts.include_dirs.emplace_back(arg.substr(2));
        } else if (arg == "--dialect" || arg.starts_with("--dialect=") || arg == "-x") {
            std::string_view val;
            if (!consume_opt_val(i, arg, "--dialect=", val)) {
                std::fprintf(stderr, "error: missing argument for %.*s\n",
                             static_cast<int>(arg.size()), arg.data());
                return 2;
            }
            if (!asm2aw::parse_dialect_name(val, opts.translate_dialect)) {
                std::fprintf(stderr, "error: unknown dialect '%.*s'\n",
                             static_cast<int>(val.size()), val.data());
                return 2;
            }
            opts.force_translate = true;
        } else if (arg.size() > 2 && arg.starts_with("-x")) {
            std::string_view val = arg.substr(2);
            if (!asm2aw::parse_dialect_name(val, opts.translate_dialect)) {
                std::fprintf(stderr, "error: unknown dialect '%.*s'\n",
                             static_cast<int>(val.size()), val.data());
                return 2;
            }
            opts.force_translate = true;
        } else if (arg == "-msyntax=intel") {
            opts.translate_dialect = asm2aw::Dialect::GasIntelX86_64;
            opts.force_translate = true;
        } else if (arg == "-msyntax=att") {
            opts.translate_dialect = asm2aw::Dialect::GasAttX86_64;
            opts.force_translate = true;
        } else if (arg == "--defsym" || arg.starts_with("--defsym=")) {
            std::string_view val;
            if (!consume_opt_val(i, arg, "--defsym=", val) ||
                !parse_def_pair(val, opts.defines, opts.undefines)) {
                std::fprintf(stderr, "error: invalid or missing argument for --defsym\n");
                return 2;
            }
        } else if (arg.size() > 2 && arg.starts_with("-D")) {
            if (!parse_def_pair(arg.substr(2), opts.defines, opts.undefines)) {
                std::fprintf(stderr, "error: invalid argument for -D\n");
                return 2;
            }
        } else if (arg == "-D") {
            // In GNU `as`, bare `-D` is a no-op debug flag; only consume next arg if it's a valid `IDENT=VAL`
            // (never steal a subsequent option like `-march=x86-64` or `--target=...`!).
            if (i + 1 < argc) {
                std::string_view next = argv[i + 1];
                auto eq = next.find('=');
                if (!next.starts_with("-") && eq != std::string_view::npos &&
                    is_valid_macro_ident(next.substr(0, eq))) {
                    (void)parse_def_pair(argv[++i], opts.defines, opts.undefines);
                }
            }
        } else if (arg == "-U") {
            if (i + 1 >= argc || !is_valid_macro_ident(argv[++i])) {
                std::fprintf(stderr, "error: invalid or missing argument for -U\n");
                return 2;
            }
            std::string sym(argv[i]);
            std::erase_if(opts.defines, [&](const auto& kv) { return kv.first == sym; });
            opts.undefines.push_back(std::move(sym));
        } else if (arg.size() > 2 && arg.starts_with("-U")) {
            std::string_view sym_sv = arg.substr(2);
            if (!is_valid_macro_ident(sym_sv)) {
                std::fprintf(stderr, "error: invalid argument for -U\n");
                return 2;
            }
            std::string sym(sym_sv);
            std::erase_if(opts.defines, [&](const auto& kv) { return kv.first == sym; });
            opts.undefines.push_back(std::move(sym));
        } else if (arg == "-O" || arg == "-O1" || arg == "-O2" || arg == "--optimize") {
            opts.optimize = true;
        } else if (arg == "-O0") {
            opts.optimize = false;
        } else if (arg == "-g0" || arg == "--no-debug") {
            opts.emit_debug_unwind = false;
        } else if (arg == "-g" || arg == "-g1" || arg == "-g2" || arg == "-g3" ||
                   arg == "--gen-debug" || arg == "--gdwarf-2" || arg == "--gdwarf-3" ||
                   arg == "--gdwarf-4" || arg == "--gdwarf-5" ||
                   arg == "--gdwarf2" || arg == "--gdwarf3" ||
                   arg == "--gdwarf4" || arg == "--gdwarf5") {
            opts.emit_debug_unwind = true;
        } else if (arg == "-W" || arg == "--no-warn") {
            opts.suppress_warnings = true;
        } else if (arg == "--warn") {
            opts.suppress_warnings = false;
        } else if (arg == "--fatal-warnings") {
            opts.fatal_warnings = true;
        } else if (arg == "--no-fatal-warnings") {
            opts.fatal_warnings = false;
        } else if (arg == "--check") {
            opts.check_only = true;
        } else if (arg == "--check-syntax") {
            opts.check_syntax = true;
        } else if (arg == "--emit-asm") {
            opts.emit_asm = true;
        } else if (arg == "--dump-ast") {
            opts.dump_ast = true;
        } else if (arg == "--dump-hir") {
            opts.dump_hir = true;
        } else if (arg == "--dump-mir") {
            opts.dump_mir = true;
        } else if (arg == "--dump-cfg") {
            opts.dump_cfg = true;
        } else if (arg == "--encode-hex" || arg.starts_with("--encode-hex=")) {
            std::string_view val;
            if (!consume_opt_val(i, arg, "--encode-hex=", val)) {
                std::fprintf(stderr, "error: missing argument for --encode-hex\n");
                return 2;
            }
            opts.encode_hex_line = true;
            opts.encode_line = std::string(val);
        } else if (arg == "-MD" || arg == "--MD" || arg == "-macos_version_min") {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "error: missing argument for %.*s\n",
                             static_cast<int>(arg.size()), arg.data());
                return 2;
            }
            ++i;
        } else if (is_benign_as_compat_flag(arg)) {
            // Accepted for drop-in GNU/macOS `as` compatibility
        } else if (!arg.empty() && arg[0] == '-') {
            std::fprintf(stderr, "error: unknown option '%.*s'\n",
                         static_cast<int>(arg.size()), arg.data());
            return 2;
        } else {
            opts.input_paths.emplace_back(arg);
        }
    }

    if (opts.show_help) {
        print_usage();
        return 0;
    }

    if (opts.print_version) {
        if (version_exit_immediate) {
            std::printf("%s\n", kAsmwiseVersion);
            return 0;
        }
        std::fprintf(stderr, "%s\n", kAsmwiseVersion);
        if (opts.input_paths.empty() && !opts.encode_hex_line && opts.output_path.empty() &&
            stdin_is_tty()) {
            return 0;
        }
    }

    if (opts.encode_hex_line) {
        if (opts.target.arch == gen::ArchKind::X86_64) {
            return encode_single_line<arch::X86_64>(opts.encode_line);
        }
        return encode_single_line<arch::AArch64>(opts.encode_line);
    }

    if (opts.input_paths.empty()) {
        if (!stdin_is_tty()) {
            opts.input_paths.emplace_back("-");
        } else {
            print_usage();
            return 2;
        }
    }

    // Decide whether inputs should be transparently translated via `asm2aw`
    bool translate_via_asm2aw = opts.force_translate;
    bool any_aw = false;
    bool any_foreign = false;
    for (const auto& p : opts.input_paths) {
        if (has_aw_ext(p)) any_aw = true;
        if (has_foreign_asm_ext(p)) any_foreign = true;
    }
    if (any_aw && any_foreign && !opts.force_translate) {
        std::fprintf(stderr, "error: cannot mix .aw and foreign assembly inputs in a single invocation\n");
        return 2;
    }
    if (!translate_via_asm2aw && any_foreign) {
        translate_via_asm2aw = true;
    }
    if (!translate_via_asm2aw && opts.input_paths.size() > 1) {
        std::fprintf(stderr, "error: multiple .aw input files are not supported (use `import` statements)\n");
        return 2;
    }

    std::string stdin_buf;
    bool have_stdin_buf = false;
    if (!translate_via_asm2aw && opts.input_paths.size() == 1 && opts.input_paths[0] == "-") {
        if (!read_path_or_stdin("-", stdin_buf)) {
            std::fprintf(stderr, "error: cannot read stdin\n");
            return 1;
        }
        have_stdin_buf = true;
        if (!looks_like_aw_source(stdin_buf)) {
            translate_via_asm2aw = true;
        }
    }

    std::string translated_aw;
    if (translate_via_asm2aw) {
        std::vector<std::string> raw_bufs;
        raw_bufs.reserve(opts.input_paths.size());
        std::vector<std::string_view> raw_views;
        raw_views.reserve(opts.input_paths.size());
        for (const auto& p : opts.input_paths) {
            if (p == "-" && have_stdin_buf) {
                raw_bufs.push_back(std::move(stdin_buf));
                have_stdin_buf = false;
            } else {
                std::string buf;
                if (!read_path_or_stdin(p, buf)) {
                    std::fprintf(stderr, "error: cannot open '%s'\n", p.c_str());
                    return 1;
                }
                raw_bufs.push_back(std::move(buf));
            }
        }
        for (const auto& b : raw_bufs) raw_views.push_back(b);

        asm2aw::TranslateOptions topts;
        topts.dialect = opts.translate_dialect;
        topts.preserve_comments = false;
        topts.defines = opts.defines;
        topts.undefines = opts.undefines;
        topts.include_dirs = opts.include_dirs;
        topts.source_name = opts.input_paths[0];
        if (opts.target_explicit) {
            topts.abi = opts.target.default_abi;
            topts.abi_explicit = true;
            // When user explicitly selected AArch64 (`-arch arm64` / `--target aarch64-*`)
            // and did not force a dialect, hint GAS AArch64 if auto-detect falls back to x86-64.
            if (topts.dialect == asm2aw::Dialect::Auto && opts.target.arch == gen::ArchKind::AArch64 &&
                !raw_views.empty()) {
                asm2aw::Dialect det = asm2aw::detect_dialect(raw_views[0]);
                if (det != asm2aw::Dialect::ArmAsm64) {
                    topts.dialect = asm2aw::Dialect::GasAArch64;
                }
            }
        }

        // If target wasn't explicitly specified, infer target arch/ABI from first input dialect
        // (handles BOTH x86-64 on ARM64 hosts and AArch64 on x86-64 hosts!).
        if (!opts.target_explicit && !raw_views.empty()) {
            asm2aw::Dialect det =
                (topts.dialect == asm2aw::Dialect::Auto) ? asm2aw::detect_dialect(raw_views[0]) : topts.dialect;
            if (det == asm2aw::Dialect::GasAArch64 || det == asm2aw::Dialect::ArmAsm64) {
                opts.target.arch = gen::ArchKind::AArch64;
                if (det == asm2aw::Dialect::ArmAsm64) {
                    opts.target.os = "windows";
                    opts.target.format = obj::ObjectFormat::COFF64;
                    opts.target.default_abi = gen::AbiKind::win_arm64;
                } else {
                    opts.target.default_abi =
                        (opts.target.os == "macos")
                            ? gen::AbiKind::apple_arm64
                            : ((opts.target.os == "windows") ? gen::AbiKind::win_arm64
                                                             : gen::AbiKind::aapcs64);
                }
            } else if (det == asm2aw::Dialect::MasmX86_64) {
                opts.target.arch = gen::ArchKind::X86_64;
                opts.target.os = "windows";
                opts.target.format = obj::ObjectFormat::COFF64;
                opts.target.default_abi = gen::AbiKind::win64;
            } else {
                opts.target.arch = gen::ArchKind::X86_64;
                opts.target.default_abi =
                    (opts.target.os == "windows") ? gen::AbiKind::win64 : gen::AbiKind::sysv64;
            }
        }

        auto tres = asm2aw::translate_files(raw_views, topts);
        if (!tres.ok) {
            std::fprintf(stderr, "error: asm2aw translation failed: %s\n", tres.error.c_str());
            return 1;
        }
        translated_aw = std::move(tres.aw_source);
    }

    SourceManager sm;
    fe::AstContext ast;
    StringInterner interner;
    DiagEngine diag;

    const std::string& primary_input = opts.input_paths[0];

    if (opts.check_syntax) {
        std::string content;
        if (translate_via_asm2aw) {
            content = std::move(translated_aw);
        } else if (have_stdin_buf) {
            content = std::move(stdin_buf);
        } else if (!read_path_or_stdin(primary_input, content)) {
            std::fprintf(stderr, "error: cannot open '%s'\n", primary_input.c_str());
            return 1;
        }
        FileId fid = sm.add_file(primary_input, std::move(content));
        fe::Lexer lex(sm, fid, diag);
        auto toks = lex.tokenize();
        fe::Parser parser(toks, ast, diag);
        parser.parse_file(ast.root_decls);
        if (diag.has_errors()) {
            std::fprintf(stderr, "%s", diag.render_all(sm).c_str());
            return 1;
        }
        return 0;
    }

    fe::ModuleLoader loader(sm, ast, diag, opts.include_dirs);
    auto root = translate_via_asm2aw
                    ? loader.load_memory(primary_input, std::move(translated_aw))
                    : (have_stdin_buf ? loader.load_memory("<stdin>", std::move(stdin_buf))
                                      : loader.load_file(primary_input));
    if (!root.has_value() || diag.has_errors()) {
        std::fprintf(stderr, "%s", diag.render_all(sm).c_str());
        return 1;
    }

    if (opts.dump_ast) {
        ast.root_decls = loader.modules()[*root].decls;
        std::printf("%s", fe::dump_ast(ast).c_str());
    }

    sema::Resolver resolver(ast, interner, diag, opts.target.to_sema_env());
    auto hir = resolver.resolve(loader, *root);
    if (diag.has_errors()) {
        std::fprintf(stderr, "%s", diag.render_all(sm).c_str());
        return 1;
    }

    if (opts.dump_hir) {
        std::printf("%s", sema::dump_hir(hir).c_str());
    }

    auto run_backend = [&]<arch::TargetArch Arch>() -> int {
        auto mir_mod = mir::lower_hir_to_mir<Arch>(ast, hir, diag);
        if (!mir_mod.has_value() || diag.has_errors()) {
            std::fprintf(stderr, "%s", diag.render_all(sm).c_str());
            return 1;
        }
        // Release AST and HIR memory immediately after MIR lowering to minimize peak RSS!
        ast = fe::AstContext{};
        hir = sema::HirModule{};

        mir::CfgBuildPass<Arch> cfg_pass;
        mir::NoSpillRegAllocPass<Arch> regalloc_pass;
        mir::StackVerifyPass<Arch> stack_pass;
        mir::LivenessVerifyPass<Arch> live_pass;
        mir::FlagVerifyPass<Arch> flag_pass;
        mir::ResultVerifyPass<Arch> res_pass;
        mir::ContextVerifyPass<Arch> ctx_pass;
        mir::OwnershipVerifyPass<Arch> own_pass;
        mir::RefinementVerifyPass<Arch> ref_pass;
        mir::LockVerifyPass<Arch> lock_pass;
        mir::MicroarchLintPass<Arch> lint_pass;
        mir::OptInOptimizerPass<Arch> opt_pass(opts.optimize);
        mir::run_pipeline<Arch>(*mir_mod, diag, cfg_pass, regalloc_pass, stack_pass, live_pass,
                                flag_pass, res_pass, ctx_pass, own_pass, ref_pass, lock_pass,
                                lint_pass, opt_pass);

        if (opts.dump_cfg) {
            std::printf("%s", mir::dump_cfg(*mir_mod).c_str());
        }
        if (diag.has_errors()) {
            std::fprintf(stderr, "%s", diag.render_all(sm).c_str());
            return 1;
        }
        if (diag.warning_count() > 0 && !opts.suppress_warnings) {
            std::fprintf(stderr, "%s", diag.render_all(sm).c_str());
            if (opts.fatal_warnings) {
                std::fprintf(stderr, "error: warnings treated as fatal (--fatal-warnings)\n");
                return 1;
            }
        }

        if (opts.emit_asm || opts.dump_mir) {
            if constexpr (std::is_same_v<Arch, arch::X86_64>) {
                std::printf("%s", arch::x86_64::print_module(*mir_mod).c_str());
            } else {
                std::printf("%s", arch::aarch64::print_module(*mir_mod).c_str());
            }
        }

        if (opts.check_only) return 0;

        auto obj = mir::layout_and_encode(*mir_mod, sm, opts.target.format,
                                          opts.emit_debug_unwind, diag);
        if (!obj.has_value() || diag.has_errors()) {
            std::fprintf(stderr, "%s", diag.render_all(sm).c_str());
            return 1;
        }
        // Release MIR memory before LLVM MC object emission to lower peak RSS!
        *mir_mod = mir::MirModule<Arch>{};

        if (opts.output_path.empty()) {
            if (opts.invoked_as_as || primary_input == "-" || opts.input_paths.size() > 1) {
                opts.output_path = "a.out";
            } else {
                opts.output_path = primary_input + ".o";
            }
        }
        auto wres = obj::write_object_file(*obj, opts.output_path, diag);
        if (!wres.has_value() || diag.has_errors()) {
            std::fprintf(stderr, "%s", diag.render_all(sm).c_str());
            return 1;
        }
        return 0;
    };

    if (opts.target.arch == gen::ArchKind::X86_64) {
        return run_backend.template operator()<arch::X86_64>();
    }
    return run_backend.template operator()<arch::AArch64>();
}

}  // namespace aw::driver
