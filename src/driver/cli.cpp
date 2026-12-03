#include "driver/cli.hpp"

#include "arch/aarch64/encode.hpp"
#include "arch/x86_64/encode.hpp"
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
#include <format>
#include <fstream>
#include <sstream>

namespace aw::driver {

namespace {

void print_usage() {
    std::printf(
        "asmwise — strongly typed, statically verified native assembler (x86-64 & aarch64)\n\n"
        "Usage: asmwise [options] <input.aw>\n\n"
        "Options:\n"
        "  --target <triple>   Target: x86_64-linux-elf | aarch64-linux-elf |\n"
        "                              x86_64-macos-macho | aarch64-macos-macho |\n"
        "                              x86_64-windows-coff | aarch64-windows-coff\n"
        "  -o <file>           Output object file path (default: <input>.o)\n"
        "  -I <dir>            Add module import search directory\n"
        "  -O1, --optimize     Enable opt-in safe optimizer passes\n"
        "  -g0, --no-debug     Disable DWARF v5 / SEH / compact unwind emission\n"
        "  --check             Run frontend + static verifiers only (no object output)\n"
        "  --check-syntax      Run lexer + parser syntax check only (no sema/imports)\n"
        "  --emit-asm          Print lowered textual assembly to stdout\n"
        "  --dump-ast          Print parsed AST to stdout\n"
        "  --dump-hir          Print resolved HIR to stdout\n"
        "  --dump-mir          Print MIR to stdout\n"
        "  --dump-cfg          Print CFG edges to stdout\n"
        "  --encode-hex <inst> Encode a single instruction and print hex bytes\n"
        "  -h, --help          Show this help message\n");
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
    for (int i = 1; i < argc; ++i) {
        std::string_view arg = argv[i];
        if (arg == "-h" || arg == "--help") {
            opts.show_help = true;
        } else if (arg == "--target" && i + 1 < argc) {
            auto t = TargetTriple::parse(argv[++i]);
            if (!t.has_value()) {
                std::fprintf(stderr, "error: unknown target triple '%s'\n", argv[i]);
                return 2;
            }
            opts.target = *t;
        } else if (arg == "-o" && i + 1 < argc) {
            opts.output_path = argv[++i];
        } else if (arg == "-I" && i + 1 < argc) {
            opts.include_dirs.emplace_back(argv[++i]);
        } else if (arg == "-O1" || arg == "--optimize") {
            opts.optimize = true;
        } else if (arg == "-g0" || arg == "--no-debug") {
            opts.emit_debug_unwind = false;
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
        } else if (arg == "--encode-hex" && i + 1 < argc) {
            opts.encode_hex_line = true;
            opts.encode_line = argv[++i];
        } else if (!arg.empty() && arg[0] == '-') {
            std::fprintf(stderr, "error: unknown option '%.*s'\n",
                         static_cast<int>(arg.size()), arg.data());
            return 2;
        } else {
            opts.input_path = std::string(arg);
        }
    }

    if (opts.show_help) {
        print_usage();
        return 0;
    }

    if (opts.encode_hex_line) {
        if (opts.target.arch == gen::ArchKind::X86_64) {
            return encode_single_line<arch::X86_64>(opts.encode_line);
        }
        return encode_single_line<arch::AArch64>(opts.encode_line);
    }

    if (opts.input_path.empty()) {
        print_usage();
        return 2;
    }

    SourceManager sm;
    fe::AstContext ast;
    StringInterner interner;
    DiagEngine diag;

    if (opts.check_syntax) {
        std::ifstream ifs(opts.input_path, std::ios::binary | std::ios::ate);
        if (!ifs) {
            std::fprintf(stderr, "error: cannot open '%s'\n", opts.input_path.c_str());
            return 1;
        }
        auto sz = ifs.tellg();
        std::string content;
        if (sz > 0) {
            content.resize(static_cast<std::size_t>(sz));
            ifs.seekg(0, std::ios::beg);
            ifs.read(content.data(), sz);
            content.resize(static_cast<std::size_t>(ifs.gcount()));
        } else if (sz < 0) {
            ifs.clear();
            std::ostringstream ss;
            ss << ifs.rdbuf();
            content = std::move(ss).str();
        }
        FileId fid = sm.add_file(opts.input_path, std::move(content));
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
    auto root = loader.load_file(opts.input_path);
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
        if (diag.warning_count() > 0) {
            std::fprintf(stderr, "%s", diag.render_all(sm).c_str());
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

        if (opts.output_path.empty()) opts.output_path = opts.input_path + ".o";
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
