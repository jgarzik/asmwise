#include "frontend/loader.hpp"
#include "mir/cfg.hpp"
#include "mir/layout.hpp"
#include "mir/lower.hpp"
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
#include "sema/resolver.hpp"
#include "tests/test_harness.hpp"

using namespace aw;

namespace {

template <arch::TargetArch Arch>
DiagEngine run_all_checks(std::string_view src, sema::TargetEnv env = {}) {
    SourceManager sm;
    fe::AstContext ast;
    StringInterner interner;
    DiagEngine diag;
    fe::ModuleLoader loader(sm, ast, diag);
    auto mod = loader.load_memory("p56.aw", std::string(src));
    if (!mod.has_value() || diag.has_errors()) return diag;
    sema::Resolver res(ast, interner, diag, env);
    auto hir = res.resolve(loader, *mod);
    if (diag.has_errors()) return diag;
    auto mir_mod = mir::lower_hir_to_mir<Arch>(ast, hir, diag);
    if (!mir_mod.has_value() || diag.has_errors()) return diag;

    mir::CfgBuildPass<Arch> cfg;
    mir::NoSpillRegAllocPass<Arch> ra;
    mir::StackVerifyPass<Arch> sv;
    mir::LivenessVerifyPass<Arch> lv;
    mir::FlagVerifyPass<Arch> fv;
    mir::ResultVerifyPass<Arch> rv;
    mir::ContextVerifyPass<Arch> cv;
    mir::OwnershipVerifyPass<Arch> ov;
    mir::RefinementVerifyPass<Arch> refv;
    mir::LockVerifyPass<Arch> lkv;
    mir::run_pipeline<Arch>(*mir_mod, diag, cfg, ra, sv, lv, fv, rv, cv, ov, refv, lkv);
    return diag;
}

bool has_code(const DiagEngine& diag, std::string_view code) {
    for (const auto& d : diag.all()) {
        if (d.code == code) return true;
    }
    return false;
}

}  // namespace

AW_TEST(phase5_6, no_spill_regalloc_succeeds_and_fails_on_exhaustion) {
    // 1. Valid symbolic auto allocation
    {
        auto d = run_all_checks<arch::X86_64>(R"(
pub fn auto_regs(x: u64 @ rdi, y: u64 @ rsi) -> u64 @ rax abi(sysv64) {
    reg a: u64 = auto(caller_saved, exclude: rax, rdi, rsi)
    reg b: u64 = auto(caller_saved, exclude: rax, rdi, rsi)
    mov a, x
    mov b, y
    add a, b
    mov rax, a
    return
}
)");
        AW_CHECK(!d.has_errors());
    }

    // 2. Register exhaustion without spilling -> E0303!
    {
        auto d = run_all_checks<arch::X86_64>(R"(
pub fn spill_err(x: u64 @ rdi) -> u64 @ rax abi(sysv64) {
    reg r1: u64 = auto(callee_saved, exclude: rbx, r12, r13, r14, r15)
    mov r1, x
    mov rax, r1
    return
}
)");
        AW_CHECK(has_code(d, "E0303"));
    }
}

AW_TEST(phase5_6, custom_context_handler_verification) {
    // 1. Valid handler exiting through declared `dispatch`
    {
        auto d = run_all_checks<arch::X86_64>(R"(
context MiniVM {
    entry: jump
    stack_alignment: 16
    pinned ip: ptr<u8> @ rbx
    input arg: u32 @ ecx
    scratch: rax, rcx, rdx
    exit: dispatch
}
handler op_good in MiniVM {
    mov eax, arg
    jmp dispatch
}
)");
        AW_CHECK(!d.has_errors());
    }

    // 2. Handler exiting via `ret` instead of `dispatch` -> E0405!
    {
        auto d = run_all_checks<arch::X86_64>(R"(
context MiniVM {
    entry: jump
    pinned ip: ptr<u8> @ rbx
    exit: dispatch
}
handler op_bad in MiniVM {
    nop
    ret
}
)");
        AW_CHECK(has_code(d, "E0405"));
    }
}

AW_TEST(phase5_6, ownership_leak_and_use_after_consume) {
    // 1. Leaked owned resource on exit -> E0600
    {
        auto d = run_all_checks<arch::X86_64>(R"(
struct Obj { val: u64 }
extern fn obj_new() -> owned<Obj> @ rax abi(sysv64)
fn leak_obj() abi(sysv64) frame(auto) {
    call obj_new()
    return
}
)");
        AW_CHECK(has_code(d, "E0600"));
    }

    // 2. Use after consume -> E0601
    {
        auto d = run_all_checks<arch::X86_64>(R"(
struct Obj { val: u64 }
extern fn obj_new() -> owned<Obj> @ rax abi(sysv64)
extern fn obj_drop(o: consume<Obj> @ rdi) abi(sysv64)
fn uaf_obj() abi(sysv64) frame(auto) {
    call obj_new() -> obj
    call obj_drop(obj)
    mov rax, [rdi]
    return
}
)");
        AW_CHECK(has_code(d, "E0601"));
    }

    // 3. Proper consume OR return of owned<Obj> -> ZERO errors!
    {
        auto d = run_all_checks<arch::X86_64>(R"(
struct Obj { val: u64 }
extern fn obj_new() -> owned<Obj> @ rax abi(sysv64)
extern fn obj_drop(o: consume<Obj> @ rdi) abi(sysv64)
fn clean_drop() abi(sysv64) frame(auto) {
    call obj_new() -> obj
    call obj_drop(obj)
    return
}
fn clean_return() -> owned<Obj> @ rax abi(sysv64) frame(auto) {
    call obj_new()
    return
}
)");
        AW_CHECK(!d.has_errors());
    }
}

AW_TEST(phase5_6, refinement_atomic_and_lock_verification) {
    // 1. Unrefined nullable dereference -> E0602
    {
        auto d = run_all_checks<arch::X86_64>(R"(
extern fn maybe_ptr() -> ptr<u64> @ rax abi(sysv64) fails(rax == 0)
fn bad_null_deref() -> u64 @ rax abi(sysv64) frame(auto) {
    call maybe_ptr()
    mov rax, [rax]
    return
}
)");
        AW_CHECK(has_code(d, "E0602"));
    }

    // 2. Non-atomic access to atomic<u32> -> E0603, unguarded field -> E0604, leaked lock -> E0605
    {
        auto d = run_all_checks<arch::X86_64>(R"(
struct Box layout(explicit) {
    mu: u32 @ 0
    rc: atomic<u32> @ 4
    guarded(mu) {
        len: u64 @ 8
    }
}
extern fn lock_mu() abi(sysv64) acquires(mu)
extern fn unlock_mu() abi(sysv64) releases(mu)

fn bad_concurrency(b: ptr<Box> @ rdi) abi(sysv64) frame(auto) {
    mov eax, [b.rc]
    mov rcx, [b.len]
    call lock_mu()
    return
}
)");
        AW_CHECK(has_code(d, "E0603"));
        AW_CHECK(has_code(d, "E0604"));
        AW_CHECK(has_code(d, "E0605"));
    }

    // 3. Proper atomic.add + lock/unlock around guarded field -> ZERO errors!
    {
        auto d = run_all_checks<arch::X86_64>(R"(
struct Box layout(explicit) {
    mu: u32 @ 0
    rc: atomic<u32> @ 4
    guarded(mu) {
        len: u64 @ 8
    }
}
extern fn lock_mu() abi(sysv64) acquires(mu)
extern fn unlock_mu() abi(sysv64) releases(mu)

fn good_concurrency(b: ptr<Box> @ rdi) -> u64 @ rax abi(sysv64) frame(auto) {
    local saved_b: ptr<Box>
    mov [saved_b], b
    atomic.add [b.rc], 1
    call lock_mu()
    mov b, [saved_b]
    mov rax, [b.len]
    local res: u64
    mov [res], rax
    call unlock_mu()
    mov rax, [res]
    return
}
)");
        AW_CHECK(!d.has_errors());
    }
}
