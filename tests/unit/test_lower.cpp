#include "arch/aarch64/encode.hpp"
#include "arch/x86_64/encode.hpp"
#include "frontend/loader.hpp"
#include "mir/layout.hpp"
#include "mir/lower.hpp"
#include "obj/llvm_writer.hpp"
#include "sema/resolver.hpp"
#include "tests/test_harness.hpp"

using namespace aw;

AW_TEST(lower, x86_64_end_to_end_lowering_and_encoding) {
    SourceManager sm;
    fe::AstContext ast;
    StringInterner interner;
    DiagEngine diag;
    fe::ModuleLoader loader(sm, ast, diag);

    auto mod = loader.load_memory("sum.aw", R"(
struct Pair layout(explicit) {
    first:  u32 @ 0
    second: u32 @ 4
}

pub fn sum_loop(n: u64 @ rdi) -> u64 @ rax abi(sysv64) frame(auto) {
    local acc: u64
    reg i: u64 = rcx

    zero rax
    mov [acc], rax
    mov i, n

    while i != 0 {
        add [acc], i
        dec i
    }

    mov rax, [acc]
    return
}

pub fn sum_pair(p: ptr<Pair> @ rdi) -> u32 @ eax abi(sysv64) {
    mov eax, [p.first]
    add eax, [p.second]
    return
}
)");
    AW_REQUIRE(mod.has_value());
    sema::Resolver res(ast, interner, diag, sema::TargetEnv{});
    auto hir = res.resolve(loader, *mod);
    AW_REQUIRE(!diag.has_errors());

    auto mir_mod = mir::lower_hir_to_mir<arch::X86_64>(ast, hir, diag);
    if (diag.has_errors()) std::fprintf(stderr, "%s\n", diag.render_all(sm).c_str());
    AW_REQUIRE(mir_mod.has_value());

    auto obj = mir::layout_and_encode(*mir_mod, sm, obj::ObjectFormat::ELF64, true, diag);
    if (diag.has_errors()) std::fprintf(stderr, "%s\n", diag.render_all(sm).c_str());
    AW_REQUIRE(obj.has_value());

    auto bytes = obj::emit_object_bytes(*obj, diag);
    AW_REQUIRE(bytes.has_value());
    AW_CHECK_EQ((*bytes)[0], 0x7F);
}

AW_TEST(lower, aarch64_end_to_end_lowering_and_encoding) {
    SourceManager sm;
    fe::AstContext ast;
    StringInterner interner;
    DiagEngine diag;
    fe::ModuleLoader loader(sm, ast, diag);

    auto mod = loader.load_memory("arm_sum.aw", R"(
pub fn sum_arm(a: u64 @ x0, b: u64 @ x1) -> u64 @ x0 abi(aapcs64) frame(auto) {
    local tmp: u64
    str a, [tmp]
    add x0, a, b
    if x0 != 0 {
        add x0, x0, #1
    }
    return
}
)");
    AW_REQUIRE(mod.has_value());
    sema::TargetEnv env{gen::ArchKind::AArch64, "linux", gen::AbiKind::aapcs64};
    sema::Resolver res(ast, interner, diag, env);
    auto hir = res.resolve(loader, *mod);
    AW_REQUIRE(!diag.has_errors());

    auto mir_mod = mir::lower_hir_to_mir<arch::AArch64>(ast, hir, diag);
    if (diag.has_errors()) std::fprintf(stderr, "%s\n", diag.render_all(sm).c_str());
    AW_REQUIRE(mir_mod.has_value());

    auto obj = mir::layout_and_encode(*mir_mod, sm, obj::ObjectFormat::ELF64, true, diag);
    if (diag.has_errors()) std::fprintf(stderr, "%s\n", diag.render_all(sm).c_str());
    AW_REQUIRE(obj.has_value());

    auto bytes = obj::emit_object_bytes(*obj, diag);
    AW_REQUIRE(bytes.has_value());
    AW_CHECK_EQ((*bytes)[0], 0x7F);
}

AW_TEST(lower, detects_field_width_mismatch_and_reg_alias_collision) {
    SourceManager sm;
    fe::AstContext ast;
    StringInterner interner;
    DiagEngine diag;
    fe::ModuleLoader loader(sm, ast, diag);

    auto mod = loader.load_memory("err.aw", R"(
struct Obj { count: u32 }
pub fn bad(o: ptr<Obj> @ rdi) abi(sysv64) {
    reg a = rbx
    reg b = ebx
    mov rax, [o.count]
    return
}
)");
    AW_REQUIRE(mod.has_value());
    sema::Resolver res(ast, interner, diag, sema::TargetEnv{});
    auto hir = res.resolve(loader, *mod);
    auto mir_mod = mir::lower_hir_to_mir<arch::X86_64>(ast, hir, diag);
    (void)mir_mod;

    bool has_e0301 = false, has_e0204 = false;
    for (const auto& d : diag.all()) {
        if (d.code == "E0301") has_e0301 = true;
        if (d.code == "E0204") has_e0204 = true;
    }
    AW_CHECK(has_e0301);
    AW_CHECK(has_e0204);
}
