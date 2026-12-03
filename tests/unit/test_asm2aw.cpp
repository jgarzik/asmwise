#include "asm2aw/preprocess.hpp"
#include "asm2aw/translator.hpp"
#include "core/diag.hpp"
#include "core/intern.hpp"
#include "core/source.hpp"
#include "frontend/lexer.hpp"
#include "frontend/loader.hpp"
#include "frontend/parser.hpp"
#include "mir/cfg.hpp"
#include "mir/layout.hpp"
#include "mir/lower.hpp"
#include "sema/resolver.hpp"
#include "tests/test_harness.hpp"

using namespace aw;

namespace {

template <typename Arch>
bool assemble_aw_source(std::string_view src, gen::ArchKind arch_kind, gen::AbiKind abi,
                        std::string& err_out) {
    SourceManager sm;
    DiagEngine diag;
    StringInterner interner;
    fe::AstContext ast;

    fe::ModuleLoader loader(sm, ast, diag);
    auto root = loader.load_memory("<asm2aw_test>", std::string(src));
    if (!root.has_value() || diag.has_errors()) {
        err_out = diag.render_all(sm);
        return false;
    }

    sema::TargetEnv env{arch_kind, "linux", abi};
    sema::Resolver resolver(ast, interner, diag, env);
    auto hir = resolver.resolve(loader, *root);
    if (diag.has_errors()) {
        err_out = diag.render_all(sm);
        return false;
    }

    auto mir = mir::lower_hir_to_mir<Arch>(ast, hir, diag);
    if (!mir.has_value() || diag.has_errors()) {
        err_out = diag.render_all(sm);
        return false;
    }

    mir::CfgBuildPass<Arch> cfg;
    cfg.run(*mir, diag);

    auto obj = mir::layout_and_encode<Arch>(*mir, sm, obj::ObjectFormat::ELF64, false, diag);
    if (!obj.has_value() || diag.has_errors()) {
        err_out = diag.render_all(sm);
        return false;
    }
    return !obj->text_bytes.empty();
}

}  // namespace

AW_TEST(asm2aw, gas_att_x86_64_roundtrip) {
    const char* gas = R"(
    .text
    .globl sum_loop
    .type sum_loop, @function
sum_loop:
    xorl %eax, %eax
    testq %rdi, %rdi
    jz 2f
1:
    addq %rdi, %rax
    decq %rdi
    jnz 1b
2:
    leaq 16(%rax, %rdi, 8), %rdx
    movzbq (%rsi), %rcx
    addq %rcx, %rax
    callq helper_fn@PLT
    retq
)";
    AW_CHECK_EQ(asm2aw::detect_dialect(gas), asm2aw::Dialect::GasAttX86_64);
    auto tr = asm2aw::translate(gas);
    AW_REQUIRE(tr.ok);
    AW_CHECK_EQ(tr.stats.functions_emitted, 1u);
    AW_CHECK_EQ(tr.stats.insts_skipped, 0u);
    AW_CHECK(tr.stats.insts_translated >= 10u);

    std::string err;
    bool ok = assemble_aw_source<arch::X86_64>(tr.aw_source, gen::ArchKind::X86_64,
                                               gen::AbiKind::sysv64, err);
    if (!ok) {
        std::fprintf(stderr, "Translated .aw:\n%s\nErrors:\n%s\n", tr.aw_source.c_str(), err.c_str());
    }
    AW_REQUIRE(ok);
}

AW_TEST(asm2aw, gas_intel_x86_64_roundtrip) {
    const char* gas = R"(
    .intel_syntax noprefix
    .text
    .globl add_mem
add_mem:
    push rbp
    mov rbp, rsp
    mov eax, DWORD PTR [rdi + rsi*4 + 8]
    add rax, QWORD PTR [rip + g_table]
    mov rcx, OFFSET FLAT:g_table
    pop rbp
    ret
)";
    AW_CHECK_EQ(asm2aw::detect_dialect(gas), asm2aw::Dialect::GasIntelX86_64);
    auto tr = asm2aw::translate(gas);
    AW_REQUIRE(tr.ok);
    AW_CHECK_EQ(tr.stats.functions_emitted, 1u);
    AW_CHECK_EQ(tr.stats.insts_skipped, 0u);

    std::string err;
    bool ok = assemble_aw_source<arch::X86_64>(tr.aw_source, gen::ArchKind::X86_64,
                                               gen::AbiKind::sysv64, err);
    if (!ok) {
        std::fprintf(stderr, "Translated .aw:\n%s\nErrors:\n%s\n", tr.aw_source.c_str(), err.c_str());
    }
    AW_REQUIRE(ok);
}

AW_TEST(asm2aw, gas_aarch64_roundtrip) {
    const char* gas = R"(
    .text
    .global arm_sum
    .type arm_sum, %function
arm_sum:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    mov x1, #0
    cbz x0, 2f
1:
    add x1, x1, x0
    subs x0, x0, #1
    b.ne 1b
2:
    mov x0, x1
    dmb ish
    ldp x29, x30, [sp], #16
    ret
)";
    AW_CHECK_EQ(asm2aw::detect_dialect(gas), asm2aw::Dialect::GasAArch64);
    auto tr = asm2aw::translate(gas);
    AW_REQUIRE(tr.ok);
    AW_CHECK_EQ(tr.stats.functions_emitted, 1u);
    AW_CHECK_EQ(tr.stats.insts_skipped, 0u);

    std::string err;
    bool ok = assemble_aw_source<arch::AArch64>(tr.aw_source, gen::ArchKind::AArch64,
                                                gen::AbiKind::aapcs64, err);
    if (!ok) {
        std::fprintf(stderr, "Translated .aw:\n%s\nErrors:\n%s\n", tr.aw_source.c_str(), err.c_str());
    }
    AW_REQUIRE(ok);
}

AW_TEST(asm2aw, strict_vs_skip_unsupported) {
    const char* gas = R"(
    .text
    .globl exotic
exotic:
    vaddps %ymm0, %ymm1, %ymm2
    retq
)";
    asm2aw::TranslateOptions relaxed;
    relaxed.strict = false;
    auto r1 = asm2aw::translate(gas, relaxed);
    AW_REQUIRE(r1.ok);
    AW_CHECK_EQ(r1.stats.insts_skipped, 1u);
    AW_CHECK_EQ(r1.stats.insts_translated, 1u);

    asm2aw::TranslateOptions strict_opts;
    strict_opts.strict = true;
    auto r2 = asm2aw::translate(gas, strict_opts);
    AW_CHECK(!r2.ok);
}

AW_TEST(asm2aw, att_movq_operand_order_and_atomics) {
    // Verify AT&T movq translates for GPR/mem, operand order reverses (`src, dst` -> `dst, src`),
    // indirect `call *%rax` is safely skipped (not miscompiled as direct call to symbol "rax"),
    // and Intel 32-bit `lock add DWORD PTR` maps to `lock_add32`.
    const char* att = R"(
    .text
    .globl att_check
att_check:
    movq %rdi, %rax
    movq 8(%rsp), %rbx
    subq %rsi, %rax
    lock; addq %rax, (%rdi)
    call *%rax
    retq
)";
    auto tr = asm2aw::translate(att);
    AW_REQUIRE(tr.ok);
    AW_CHECK_EQ(tr.stats.insts_translated, 5u);  // movq, movq, subq, lock addq, retq
    AW_CHECK_EQ(tr.stats.insts_skipped, 1u);     // indirect call *%rax
    AW_CHECK(tr.aw_source.find("mov rax, rdi") != std::string::npos);
    AW_CHECK(tr.aw_source.find("sub rax, rsi") != std::string::npos);
    AW_CHECK(tr.aw_source.find("lock_add qword [rdi], rax") != std::string::npos);
    AW_CHECK(tr.aw_source.find("call rax") == std::string::npos);

    std::string err;
    AW_REQUIRE(assemble_aw_source<arch::X86_64>(tr.aw_source, gen::ArchKind::X86_64,
                                                gen::AbiKind::sysv64, err));

    // Intel 32-bit lock add vs 64-bit lock add + INT64_MIN immediate
    const char* intel = R"(
    .intel_syntax noprefix
    .text
    .globl intel_atomics
intel_atomics:
    lock add DWORD PTR [rdi], eax
    lock add QWORD PTR [rdi], rax
    mov rax, -9223372036854775808
    ret
)";
    auto tr2 = asm2aw::translate(intel);
    AW_REQUIRE(tr2.ok);
    AW_CHECK_EQ(tr2.stats.insts_skipped, 0u);
    AW_CHECK(tr2.aw_source.find("lock_add32 dword [rdi], eax") != std::string::npos);
    AW_CHECK(tr2.aw_source.find("lock_add qword [rdi], rax") != std::string::npos);
    AW_REQUIRE(assemble_aw_source<arch::X86_64>(tr2.aw_source, gen::ArchKind::X86_64,
                                                gen::AbiKind::sysv64, err));
}

AW_TEST(asm2aw, aarch64_adrp_lo12_and_malformed_inputs) {
    // Verify AArch64 `adrp` + `:lo12:sym` and 2-op `movz` round-trip through asmwise cleanly.
    const char* arm = R"(
    .text
    .global arm_relocs
arm_relocs:
    adrp x0, g_sym
    add x0, x0, :lo12:g_sym
    movz x1, #42
    ret
)";
    auto tr = asm2aw::translate(arm);
    AW_REQUIRE(tr.ok);
    AW_CHECK_EQ(tr.stats.insts_skipped, 0u);
    std::string err;
    bool ok = assemble_aw_source<arch::AArch64>(tr.aw_source, gen::ArchKind::AArch64,
                                                gen::AbiKind::aapcs64, err);
    if (!ok) {
        std::fprintf(stderr, "Translated AArch64 .aw:\n%s\nErrors:\n%s\n", tr.aw_source.c_str(), err.c_str());
    }
    AW_REQUIRE(ok);

    // Malformed / adversarial inputs must NEVER crash or trigger UB (bare `*`, huge numeric labels, 32-bit base reg)
    const char* bad = R"(
    .text
    .globl bad_cases
bad_cases:
    jmp *
    movq (%eax), %rbx
    999999999999999999999:
    retq
)";
    auto tr_bad = asm2aw::translate(bad);
    AW_REQUIRE(tr_bad.ok);
    AW_CHECK_EQ(tr_bad.stats.insts_translated, 1u);  // only retq
    AW_CHECK_EQ(tr_bad.stats.insts_skipped, 2u);     // jmp *, movq (%eax)

    // Multi-file translate_files isolates `.intel_syntax` per file (no leakage into AT&T file)
    std::string_view files[2] = {
        ".intel_syntax noprefix\n.text\n.globl f_intel\nf_intel:\n  mov rax, rdi\n  ret\n",
        ".text\n.globl f_att\nf_att:\n  movq %rdi, %rax\n  retq\n",
    };
    auto tr_multi = asm2aw::translate_files(files);
    AW_REQUIRE(tr_multi.ok);
    AW_CHECK_EQ(tr_multi.stats.functions_emitted, 2u);
    AW_CHECK_EQ(tr_multi.stats.insts_skipped, 0u);
    AW_CHECK_EQ(tr_multi.stats.insts_translated, 4u);
    AW_REQUIRE(assemble_aw_source<arch::X86_64>(tr_multi.aw_source, gen::ArchKind::X86_64,
                                                gen::AbiKind::sysv64, err));
}

AW_TEST(asm2aw, preprocess_expr_and_dialect_macros) {
    // 1. Constant expression evaluator across Gas/Nasm/Masm/ArmAsm literal forms
    StringMap<int64_t> consts;
    consts["BASE"] = 16;
    consts["SHIFT"] = 3;
    int64_t val = 0;
    AW_REQUIRE(asm2aw::eval_const_expr("BASE + (1 << SHIFT) * 2 - 4", consts, asm2aw::ExprSyntax::Gas, val));
    AW_CHECK_EQ(val, 28);
    AW_REQUIRE(asm2aw::eval_const_expr("0FFh + $10 + 1010b", consts, asm2aw::ExprSyntax::Nasm, val));
    AW_CHECK_EQ(val, 0xFF + 0x10 + 10);
    AW_REQUIRE(asm2aw::eval_const_expr("0100h SHL 1 OR 3", consts, asm2aw::ExprSyntax::Masm, val));
    AW_CHECK_EQ(val, 0x203);
    AW_REQUIRE(asm2aw::eval_const_expr("&20 + 2_101", consts, asm2aw::ExprSyntax::ArmAsm, val));
    AW_CHECK_EQ(val, 0x25);
    AW_REQUIRE(asm2aw::eval_const_expr("'A' + 1", consts, asm2aw::ExprSyntax::Nasm, val));
    AW_CHECK_EQ(val, 66);
    // Division by zero cleanly returns false (no crash/UB)
    AW_CHECK(!asm2aw::eval_const_expr("10 / 0", consts, asm2aw::ExprSyntax::Gas, val));

    // 2. Zero-copy fast path when source has no directives
    const char* plain = "foo:\n  mov rax, rdi\n  ret\n";
    asm2aw::TranslateOptions opts;
    auto fast = asm2aw::preprocess_source(plain, asm2aw::Dialect::GasIntelX86_64, opts);
    AW_CHECK(fast.owned_text.empty());
    AW_CHECK_EQ(fast.text.data(), plain);

    // 3. GAS .macro + .rept + #ifdef + -D override
    const char* gas_pp = R"(
.equ STEP, 8
.macro ADD_STEP reg, val=STEP
    addq $\val, \reg
.endm
#ifdef ENABLE_EXTRA
.rept 2
    nop
.endr
#endif
ADD_STEP %rax
)";
    opts.defines = {{"ENABLE_EXTRA", "1"}};
    auto pp_gas = asm2aw::preprocess_source(gas_pp, asm2aw::Dialect::GasAttX86_64, opts);
    AW_CHECK(pp_gas.text.find("addq $STEP, %rax") != std::string_view::npos);
    AW_CHECK_EQ(pp_gas.consts["STEP"], 8);
    AW_CHECK(pp_gas.text.find("nop") != std::string_view::npos);
    AW_CHECK_EQ(pp_gas.macros_expanded, 1u);

    // 4. NASM %macro + %%local + %rep + %if
    const char* nasm_pp = R"(
%assign N 2
%macro INC_LOOP 1
%%top:
    inc %1
    jnz %%top
%endmacro
%if N == 2
INC_LOOP rax
%endif
)";
    asm2aw::TranslateOptions no_def;
    auto pp_nasm = asm2aw::preprocess_source(nasm_pp, asm2aw::Dialect::NasmX86_64, no_def);
    AW_CHECK(pp_nasm.text.find(".Lmac_1_top:") != std::string_view::npos);
    AW_CHECK(pp_nasm.text.find("inc rax") != std::string_view::npos);

    // 5. MASM MACRO + LOCAL + TEXTEQU + EQU + IFDEF
    const char* masm_pp = R"(
FRAME_SZ EQU 32
ARG1 TEXTEQU <rcx>
ZERO_IF MACRO reg
    LOCAL done
    test reg, reg
    jz done
    xor reg, reg
done:
ENDM
IFDEF _WIN64
ZERO_IF ARG1
ENDIF
)";
    auto pp_masm = asm2aw::preprocess_source(masm_pp, asm2aw::Dialect::MasmX86_64, no_def);
    AW_CHECK_EQ(pp_masm.consts["frame_sz"], 32);
    AW_CHECK(pp_masm.text.find("test rcx, rcx") != std::string_view::npos);
    AW_CHECK(pp_masm.text.find(".Lmac_1_done:") != std::string_view::npos);

    // 6. armasm64 MACRO + EQU + WHILE + :DEF:
    const char* arm_pp = R"(
CNT EQU 2
    MACRO
$lbl ADD1 $reg
$lbl
    add $reg, $reg, #1
    MEND
    IF :DEF:_M_ARM64
my_lbl ADD1 x0
    ENDIF
)";
    auto pp_arm = asm2aw::preprocess_source(arm_pp, asm2aw::Dialect::ArmAsm64, no_def);
    AW_CHECK_EQ(pp_arm.consts["cnt"], 2);
    AW_CHECK(pp_arm.text.find("my_lbl") != std::string_view::npos);
    AW_CHECK(pp_arm.text.find("add x0, x0, #1") != std::string_view::npos);

    // 7. Recursive macro cap must terminate cleanly without hanging or crashing
    const char* rec = R"(
.macro BOOM
    BOOM
.endm
BOOM
)";
    auto pp_rec = asm2aw::preprocess_source(rec, asm2aw::Dialect::GasAttX86_64, no_def);
    AW_CHECK(pp_rec.macros_expanded <= 64u);
}
