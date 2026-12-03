// Stack / callee-saved verifier regression tests.
//
// The callee-saved check models *which value* each callee-saved register and each
// tracked stack slot holds (the entry value of some callee-saved register, or
// unknown), rather than which register *names* were pushed. These tests pin down
// cases that a name-based model gets wrong in both directions.

#include "frontend/loader.hpp"
#include "mir/cfg.hpp"
#include "mir/lower.hpp"
#include "mir/pass_manager.hpp"
#include "mir/verify_stack.hpp"
#include "sema/resolver.hpp"
#include "tests/test_harness.hpp"

#include <string>
#include <string_view>

using namespace aw;

namespace {

template <arch::TargetArch Arch>
DiagEngine stack_verify(std::string_view src) {
    sema::TargetEnv env;
    if constexpr (std::is_same_v<Arch, arch::AArch64>) {
        env.arch = gen::ArchKind::AArch64;
        env.default_abi = gen::AbiKind::aapcs64;
    }
    SourceManager sm;
    fe::AstContext ast;
    StringInterner interner;
    DiagEngine diag;
    fe::ModuleLoader loader(sm, ast, diag);
    auto mod = loader.load_memory("stack.aw", std::string(src));
    if (!mod.has_value() || diag.has_errors()) return diag;
    sema::Resolver res(ast, interner, diag, env);
    auto hir = res.resolve(loader, *mod);
    if (diag.has_errors()) return diag;
    auto mir_mod = mir::lower_hir_to_mir<Arch>(ast, hir, diag);
    if (!mir_mod.has_value() || diag.has_errors()) return diag;
    mir::CfgBuildPass<Arch> cfg;
    mir::StackVerifyPass<Arch> sv;
    mir::run_pipeline<Arch>(*mir_mod, diag, cfg, sv);
    return diag;
}

bool has_code(const DiagEngine& diag, std::string_view code) {
    for (const auto& d : diag.all()) {
        if (d.code == code) return true;
    }
    return false;
}

bool has_message(const DiagEngine& diag, std::string_view needle) {
    for (const auto& d : diag.all()) {
        if (d.message.find(needle) != std::string::npos) return true;
    }
    return false;
}

std::string all_messages(const DiagEngine& diag) {
    std::string out;
    for (const auto& d : diag.all()) {
        out += std::string(d.code) + ": " + d.message + "\n";
    }
    return out;
}

struct Case {
    std::string_view name;
    std::string_view src;
    std::string_view expect;  // diagnostic code that must appear, or "" for "no errors"
};

template <arch::TargetArch Arch>
void run_cases(std::initializer_list<Case> cases) {
    for (const auto& c : cases) {
        auto d = stack_verify<Arch>(c.src);
        bool ok = c.expect.empty() ? !d.has_errors() : has_code(d, c.expect);
        if (!ok) {
            aw::test::record_failure(
                std::format("[{}] {}", Arch::kName, c.name),
                std::format("expected {}, got:\n{}",
                            c.expect.empty() ? std::string_view{"no errors"} : c.expect,
                            all_messages(d)));
        }
    }
}

}  // namespace

// Reported on Reddit: restoring callee-saved registers in the wrong order leaves rbx
// holding r12's entry value and vice versa. Both registers are "pushed then popped", so a
// name-based model accepts it.
AW_TEST(verify_stack, callee_saved_swapped_restore_x86_64) {
    auto d = stack_verify<arch::X86_64>(R"(
pub fn f() abi(sysv64) {
    push rbx
    push r12
    pop rbx
    pop r12
    ret
}
)");
    AW_CHECK(has_code(d, "E0403"));
    // The diagnostic names the register and the value it actually holds.
    AW_CHECK(has_message(d, "'rbx' holds the entry value of 'r12'"));
    AW_CHECK(has_message(d, "'r12' holds the entry value of 'rbx'"));
}

AW_TEST(verify_stack, callee_saved_value_model_x86_64) {
    run_cases<arch::X86_64>({
        // ---- must be rejected -------------------------------------------------
        {"save/restore pseudo-ops with mismatched explicit pops", R"(
pub fn f() abi(sysv64) {
    save rbx, r12
    pop rbx
    pop r12
    ret
}
)", "E0403"},
        {"push of already-modified value hides original slot", R"(
pub fn f(x: u64 @ rdi) abi(sysv64) {
    push rbx
    mov rbx, x
    push rbx
    pop rbx
    add rsp, 8
    ret
}
)", "E0403"},
        {"save slot overwritten before restore", R"(
pub fn f(x: u64 @ rdi) abi(sysv64) {
    push rbx
    mov rbx, x
    mov [rsp], x
    pop rbx
    ret
}
)", "E0403"},
        {"pushed register popped into a different callee-saved register", R"(
pub fn f() abi(sysv64) {
    push rbx
    pop r12
    ret
}
)", "E0403"},
        {"single xchg of two callee-saved registers", R"(
pub fn f() abi(sysv64) {
    xchg rbx, r12
    ret
}
)", "E0403"},
        {"one branch restores correctly, the other swaps", R"(
pub fn f(x: u64 @ rdi) abi(sysv64) {
    push rbx
    push r12
    test x, x
    jz .other
    pop r12
    pop rbx
    ret
.other:
    pop rbx
    pop r12
    ret
}
)", "E0403"},
        {"32-bit write to callee-saved register (zero-extends)", R"(
pub fn f() abi(sysv64) {
    mov ebx, 1
    ret
}
)", "E0403"},
        {"tail call with callee-saved register clobbered", R"(
extern fn g() abi(sysv64)
pub fn f() abi(sysv64) {
    mov rbx, 1
    jmp g
}
)", "E0403"},
        {"tail call with non-zero stack depth", R"(
extern fn g() abi(sysv64)
pub fn f() abi(sysv64) {
    push rbx
    jmp g
}
)", "E0404"},
        {"win64 nonvolatile rsi clobbered", R"(
pub fn f() abi(win64) {
    mov rsi, 1
    ret
}
)", "E0403"},

        // ---- must be accepted -------------------------------------------------
        {"correct LIFO restore", R"(
pub fn f(x: u64 @ rdi, y: u64 @ rsi) abi(sysv64) {
    push rbx
    push r12
    mov rbx, x
    mov r12, y
    pop r12
    pop rbx
    ret
}
)", ""},
        {"save/restore pseudo-ops", R"(
pub fn f(x: u64 @ rdi) abi(sysv64) {
    save rbx, r12, r13
    mov rbx, x
    mov r12, x
    mov r13, x
    restore rbx, r12, r13
    ret
}
)", ""},
        {"save in a caller-saved register and move back", R"(
pub fn f(x: u64 @ rdi) abi(sysv64) {
    mov rax, rbx
    mov rbx, x
    mov rbx, rax
    ret
}
)", ""},
        {"double xchg restores both registers", R"(
pub fn f() abi(sysv64) {
    xchg rbx, r12
    xchg r12, rbx
    ret
}
)", ""},
        {"save to explicit stack slot with mov", R"(
pub fn f(x: u64 @ rdi) abi(sysv64) {
    sub rsp, 8
    mov [rsp], rbx
    mov rbx, x
    mov rbx, [rsp]
    add rsp, 8
    ret
}
)", ""},
        {"win64 home-space save above the return address", R"(
pub fn f(x: u64 @ rcx) abi(win64) {
    mov [rsp + 8], rbx
    mov rbx, x
    mov rbx, [rsp + 8]
    ret
}
)", ""},
        {"sysv64 red-zone save in a leaf function", R"(
pub fn f(x: u64 @ rdi) abi(sysv64) {
    mov [rsp - 8], rbx
    mov rbx, x
    mov rbx, [rsp - 8]
    ret
}
)", ""},
        {"frame pointer epilogue: mov rsp, rbp", R"(
pub fn f(x: u64 @ rdi) abi(sysv64) {
    push rbp
    mov rbp, rsp
    push rbx
    sub rsp, 24
    mov rbx, x
    mov rbx, [rbp - 8]
    mov rsp, rbp
    pop rbp
    ret
}
)", ""},
        {"dynamic alloca recovered via lea rsp, [rbp - 8]", R"(
pub fn f(n: u64 @ rdi) abi(sysv64) {
    push rbp
    mov rbp, rsp
    push rbx
    mov rbx, n
    sub rsp, n
    lea rsp, [rbp - 8]
    pop rbx
    pop rbp
    ret
}
)", ""},
        {"dynamic alloca with leave", R"(
pub fn f(n: u64 @ rdi) abi(sysv64) {
    push rbp
    mov rbp, rsp
    sub rsp, n
    leave
    ret
}
)", ""},
        {"callee-saved restored on every path", R"(
pub fn f(x: u64 @ rdi) abi(sysv64) {
    push rbx
    mov rbx, x
    test x, x
    jz .a
    pop rbx
    ret
.a:
    pop rbx
    ret
}
)", ""},
        {"read-only use of callee-saved registers", R"(
pub fn f() -> u64 @ rax abi(sysv64) {
    mov rax, rbx
    add rax, r12
    ret
}
)", ""},
        {"tail call after restoring", R"(
extern fn g() abi(sysv64)
pub fn f(x: u64 @ rdi) abi(sysv64) {
    push rbx
    mov rbx, x
    pop rbx
    jmp g
}
)", ""},
        {"frame(auto) with explicit save/restore around a call", R"(
extern fn g() abi(sysv64)
pub fn f(x: u64 @ rdi) -> u64 @ rax abi(sysv64) frame(auto) {
    save rbx, r12
    mov rbx, x
    call g
    mov rax, rbx
    restore rbx, r12
    return
}
)", ""},
    });
}

AW_TEST(verify_stack, callee_saved_value_model_aarch64) {
    run_cases<arch::AArch64>({
        // ---- must be rejected -------------------------------------------------
        {"stp/ldp register pair swapped", R"(
pub fn f() abi(aapcs64) {
    stp x19, x20, [sp, #-16]!
    ldp x20, x19, [sp], #16
    ret
}
)", "E0403"},
        {"link register clobbered by bl without save", R"(
extern fn g() abi(aapcs64)
pub fn f() abi(aapcs64) {
    bl g
    ret
}
)", "E0403"},
        {"str/ldr into the wrong register", R"(
pub fn f() abi(aapcs64) {
    sub sp, sp, #16
    str x19, [sp, #8]
    ldr x20, [sp, #8]
    add sp, sp, #16
    ret
}
)", "E0403"},
        {"save slot released before reload", R"(
pub fn f(x: u64 @ x0) abi(aapcs64) {
    sub sp, sp, #16
    str x19, [sp]
    mov x19, x0
    add sp, sp, #16
    ldr x19, [sp, #-16]
    ret
}
)", "E0403"},
        {"d8 clobbered", R"(
pub fn f(x: u64 @ x0) abi(aapcs64) {
    fmov d8, x0
    ret
}
)", "E0403"},

        // ---- must be accepted -------------------------------------------------
        {"stp/ldp correct pair", R"(
pub fn f(x: u64 @ x0) abi(aapcs64) {
    stp x19, x20, [sp, #-16]!
    mov x19, x0
    mov x20, x0
    ldp x19, x20, [sp], #16
    ret
}
)", ""},
        {"str/ldr at an SP offset", R"(
pub fn f(x: u64 @ x0) abi(aapcs64) {
    sub sp, sp, #16
    str x19, [sp, #8]
    mov x19, x0
    ldr x19, [sp, #8]
    add sp, sp, #16
    ret
}
)", ""},
        {"non-leaf frame record with bl", R"(
extern fn g() abi(aapcs64)
pub fn f() abi(aapcs64) {
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl g
    ldp x29, x30, [sp], #16
    ret
}
)", ""},
        {"save/restore pseudo-ops", R"(
pub fn f(x: u64 @ x0) abi(aapcs64) {
    save x19, x20, x21
    mov x19, x0
    mov x20, x0
    mov x21, x0
    restore x19, x20, x21
    ret
}
)", ""},
        {"d8 saved with str/ldr", R"(
pub fn f(x: u64 @ x0) abi(aapcs64) {
    sub sp, sp, #16
    str d8, [sp]
    fmov d8, x0
    ldr d8, [sp]
    add sp, sp, #16
    ret
}
)", ""},
        {"frame pointer epilogue: mov sp, x29", R"(
pub fn f(x: u64 @ x0) abi(aapcs64) {
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    sub sp, sp, #32
    mov sp, x29
    ldp x29, x30, [sp], #16
    ret
}
)", ""},
    });
}
