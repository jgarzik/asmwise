#include "arch/x86_64/encode.hpp"
#include "frontend/loader.hpp"
#include "mir/cfg.hpp"
#include "mir/lint_passes.hpp"
#include "mir/lower.hpp"
#include "mir/opt_passes.hpp"
#include "mir/pass_manager.hpp"
#include "sema/resolver.hpp"
#include "tests/test_harness.hpp"

using namespace aw;

AW_TEST(opt_lint, advisory_warnings_and_opt_in_transformations) {
    SourceManager sm;
    fe::AstContext ast;
    StringInterner interner;
    DiagEngine diag;
    fe::ModuleLoader loader(sm, ast, diag);

    auto mod = loader.load_memory("opt.aw", R"(
pub fn sample(x: u64 @ rdi) -> u64 @ rax abi(sysv64) {
    mov rax, 0
    mov rax, rax
    mov al, dil
    jmp .done
.dead:
    nop
.done:
    ret
}
)");
    AW_REQUIRE(mod.has_value());
    sema::Resolver res(ast, interner, diag, sema::TargetEnv{});
    auto hir = res.resolve(loader, *mod);
    AW_REQUIRE(!diag.has_errors());

    // 1. Default mode (opt=false): exact instructions preserved + advisory W0001..W0004 emitted!
    auto mir_strict = mir::lower_hir_to_mir<arch::X86_64>(ast, hir, diag);
    AW_REQUIRE(mir_strict.has_value());
    mir::CfgBuildPass<arch::X86_64> cfg;
    mir::MicroarchLintPass<arch::X86_64> lint;
    mir::OptInOptimizerPass<arch::X86_64> no_opt(false);
    mir::run_pipeline<arch::X86_64>(*mir_strict, diag, cfg, lint, no_opt);
    AW_CHECK(!diag.has_errors());

    bool w1 = false, w2 = false, w3 = false, w4 = false;
    for (const auto& d : diag.all()) {
        if (d.code == "W0001") w1 = true;
        if (d.code == "W0002") w2 = true;
        if (d.code == "W0003") w3 = true;
        if (d.code == "W0004") w4 = true;
    }
    AW_CHECK(w1);
    AW_CHECK(w2);
    AW_CHECK(w3);
    AW_CHECK(w4);
    std::string strict_asm = arch::x86_64::print_module(*mir_strict);
    AW_CHECK(strict_asm.find("mov rax, rax") != std::string::npos);
    AW_CHECK(strict_asm.find("mov rax, 0") != std::string::npos);

    // 2. Opt-in mode (-O1): self-move removed, `mov rax, 0` -> `xor eax, eax`, dead block & redundant jmp removed!
    DiagEngine diag2;
    auto mir_opt = mir::lower_hir_to_mir<arch::X86_64>(ast, hir, diag2);
    AW_REQUIRE(mir_opt.has_value());
    mir::OptInOptimizerPass<arch::X86_64> yes_opt(true);
    mir::run_pipeline<arch::X86_64>(*mir_opt, diag2, cfg, yes_opt);
    std::string opt_asm = arch::x86_64::print_module(*mir_opt);
    AW_CHECK(opt_asm.find("mov rax, rax") == std::string::npos);
    AW_CHECK(opt_asm.find("xor eax, eax") != std::string::npos);
    AW_CHECK(opt_asm.find(".dead") == std::string::npos);
    AW_CHECK(opt_asm.find("jmp .done") == std::string::npos);
}
