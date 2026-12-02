#include "frontend/loader.hpp"
#include "mir/cfg.hpp"
#include "mir/lower.hpp"
#include "mir/pass_manager.hpp"
#include "mir/verify_flags.hpp"
#include "mir/verify_liveness.hpp"
#include "mir/verify_results.hpp"
#include "mir/verify_stack.hpp"
#include "sema/resolver.hpp"
#include "tests/test_harness.hpp"

using namespace aw;

namespace {

template <arch::TargetArch Arch>
DiagEngine verify_source(std::string_view src, sema::TargetEnv env = {}) {
    SourceManager sm;
    fe::AstContext ast;
    StringInterner interner;
    DiagEngine diag;
    fe::ModuleLoader loader(sm, ast, diag);
    auto mod = loader.load_memory("test.aw", std::string(src));
    if (!mod.has_value() || diag.has_errors()) return diag;
    sema::Resolver res(ast, interner, diag, env);
    auto hir = res.resolve(loader, *mod);
    if (diag.has_errors()) return diag;
    auto mir_mod = mir::lower_hir_to_mir<Arch>(ast, hir, diag);
    if (!mir_mod.has_value() || diag.has_errors()) return diag;

    mir::CfgBuildPass<Arch> cfg;
    mir::StackVerifyPass<Arch> sv;
    mir::LivenessVerifyPass<Arch> lv;
    mir::FlagVerifyPass<Arch> fv;
    mir::ResultVerifyPass<Arch> rv;
    mir::run_pipeline<Arch>(*mir_mod, diag, cfg, sv, lv, fv, rv);
    return diag;
}

bool has_code(const DiagEngine& diag, std::string_view code) {
    for (const auto& d : diag.all()) {
        if (d.code == code) return true;
    }
    return false;
}

}  // namespace

AW_TEST(verify, stack_merge_conflict_alignment_callee_saved_and_exit_depth) {
    // 1. Inconsistent stack depth across branches -> E0401
    {
        auto d = verify_source<arch::X86_64>(R"(
fn bad_merge(x: u64 @ rdi) abi(sysv64) {
    push rbx
    test x, x
    jz .done
    pop rbx
.done:
    ret
}
)");
        AW_CHECK(has_code(d, "E0401"));
    }

    // 2. Call-site stack misalignment (entry is 8-byte off 16, calling without push/sub) -> E0402
    {
        auto d = verify_source<arch::X86_64>(R"(
extern fn helper() abi(sysv64)
fn bad_align() abi(sysv64) {
    call helper
    ret
}
)");
        AW_CHECK(has_code(d, "E0402"));
    }

    // 3. Callee-saved register modified without push/pop -> E0403
    {
        auto d = verify_source<arch::X86_64>(R"(
fn bad_callee(x: u64 @ rdi) abi(sysv64) {
    mov rbx, x
    mov rax, rbx
    ret
}
)");
        AW_CHECK(has_code(d, "E0403"));
    }

    // 4. Proper push/pop of callee-saved & aligned call -> ZERO errors!
    {
        auto d = verify_source<arch::X86_64>(R"(
extern fn helper() abi(sysv64)
fn good_fn(x: u64 @ rdi) -> u64 @ rax abi(sysv64) {
    push rbx
    mov rbx, x
    call helper
    mov rax, rbx
    pop rbx
    ret
}
)");
        AW_CHECK(!d.has_errors());
    }
}

AW_TEST(verify, liveness_uninit_and_use_after_clobber) {
    // 1. Use of uninitialized caller-saved register -> E0500
    {
        auto d = verify_source<arch::X86_64>(R"(
fn bad_uninit() -> u64 @ rax abi(sysv64) {
    mov rax, rcx
    ret
}
)");
        AW_CHECK(has_code(d, "E0500"));
    }

    // 2. Use of caller-saved binding after call clobbers it -> E0501
    {
        auto d = verify_source<arch::X86_64>(R"(
extern fn ext_work() abi(sysv64)
fn bad_clobber(x: u64 @ rdi) -> u64 @ rax abi(sysv64) frame(auto) {
    reg length: u64 = rcx
    mov length, x
    call ext_work
    add length, 1
    mov rax, length
    return
}
)");
        AW_CHECK(has_code(d, "E0501"));
    }
}

AW_TEST(verify, cpu_flag_tracking_and_inc_preserves_cf) {
    // 1. Flag clobbered between cmp -> f and je f, .eq -> E0502
    {
        auto d = verify_source<arch::X86_64>(R"(
fn bad_flags(a: u64 @ rdi, b: u64 @ rsi) -> u64 @ rax abi(sysv64) {
    cmp a, b -> cmp_f
    add a, 8
    je cmp_f, .eq
    zero rax
    ret
.eq:
    mov rax, 1
    ret
}
)");
        AW_CHECK(has_code(d, "E0502"));
    }

    // 2. `inc` preserves CF on x86-64, so `jc sum_f, .carry` is VALID!
    {
        auto d = verify_source<arch::X86_64>(R"(
fn good_cf(a: u64 @ rdi, b: u64 @ rsi) -> u64 @ rax abi(sysv64) {
    add a, b -> sum_f
    inc b
    jc sum_f, .carry
    zero rax
    ret
.carry:
    mov rax, 1
    ret
}
)");
        AW_CHECK(!d.has_errors());
    }

    // 3. `and` leaves AF undefined, and `imul` leaves ZF undefined -> E0503
    {
        auto d = verify_source<arch::X86_64>(R"(
fn bad_undef_flag(a: u64 @ rdi, b: u64 @ rsi) -> u64 @ rax abi(sysv64) {
    imul a, b -> mul_f
    je mul_f, .zero
    zero rax
    ret
.zero:
    mov rax, 1
    ret
}
)");
        AW_CHECK(has_code(d, "E0503"));
    }
}

AW_TEST(verify, must_check_results_and_unchecked_escape) {
    // 1. Dereferencing must_check return value without checking -> E0504
    {
        auto d = verify_source<arch::X86_64>(R"(
extern fn ap_malloc(n: usize) -> ptr<u64> @ rax abi(sysv64) fails(rax == 0) must_check
fn bad_unchecked_malloc() abi(sysv64) frame(auto) {
    call ap_malloc(64)
    mov qword [rax], 1
    return
}
)");
        AW_CHECK(has_code(d, "E0504"));
    }

    // 2. Checking with `else .err` OR `ignore_result` OR explicit `test+jz` -> OK!
    {
        auto d = verify_source<arch::X86_64>(R"(
extern fn ap_malloc(n: usize) -> ptr<u64> @ rax abi(sysv64) fails(rax == 0) must_check
fn good_checked_malloc() -> u64 @ rax abi(sysv64) frame(auto) {
    call ap_malloc(64) else .err
    mov qword [rax], 1
    ignore_result call ap_malloc(16)
    mov rax, 1
    return
.err:
    zero rax
    return
}
)");
        AW_CHECK(!d.has_errors());
    }

    // 3. Granular `unchecked(stack)` suppresses ONLY stack error!
    {
        auto d = verify_source<arch::X86_64>(R"(
fn escaped_stack() abi(sysv64) {
    unchecked(stack) {
        push rbx
        ret
    }
}
)");
        AW_CHECK(!d.has_errors());
    }
}
