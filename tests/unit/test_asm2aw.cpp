#include "asm2aw/preprocess.hpp"
#include "asm2aw/translator.hpp"
#include "core/diag.hpp"
#include "core/intern.hpp"
#include "core/source.hpp"
#include "driver/cli.hpp"
#include "frontend/lexer.hpp"
#include "frontend/loader.hpp"
#include "frontend/parser.hpp"
#include "mir/cfg.hpp"
#include "mir/layout.hpp"
#include "mir/lower.hpp"
#include "sema/resolver.hpp"
#include "tests/test_harness.hpp"

#include <filesystem>
#include <fstream>

using namespace aw;

namespace {

template <typename Arch>
bool assemble_aw_source_ex(std::string_view src, gen::ArchKind arch_kind, std::string_view os_name,
                           gen::AbiKind abi, obj::ObjectFormat fmt, std::string& err_out,
                           obj::ObjectFile* obj_out = nullptr) {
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

    sema::TargetEnv env{arch_kind, std::string(os_name), abi};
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

    auto obj = mir::layout_and_encode<Arch>(*mir, sm, fmt, false, diag);
    if (!obj.has_value() || diag.has_errors()) {
        err_out = diag.render_all(sm);
        return false;
    }
    bool ok = !obj->text_bytes.empty();
    if (obj_out) *obj_out = std::move(*obj);
    return ok;
}

template <typename Arch>
bool assemble_aw_source(std::string_view src, gen::ArchKind arch_kind, gen::AbiKind abi,
                        std::string& err_out) {
    return assemble_aw_source_ex<Arch>(src, arch_kind, "linux", abi, obj::ObjectFormat::ELF64,
                                       err_out);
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

AW_TEST(asm2aw, gas_data_macros_darwin_and_windows) {
    // 1. GAS .rodata/.data/.bss real byte emission + GAS .macro/.equ/#ifdef end-to-end
    const char* gas_data = R"(
#ifdef ADD_BIAS
.equ BIAS, 7
#else
.equ BIAS, 0
#endif
.macro ADD_CONST reg, imm
    addq $\imm, \reg
.endm
    .section .rodata
msg:
    .asciz "Hi!"
    .byte 0x2A
    .data
tbl:
    .quad 0x1122334455667788
    .bss
scratch:
    .zero 32
    .comm shared_buf, 16, 8
    .text
    .globl use_data
use_data:
    leaq msg(%rip), %rax
    movq tbl(%rip), %rcx
    leaq scratch(%rip), %rdx
    ADD_CONST %rcx, BIAS
    addq %rcx, %rax
    retq
)";
    asm2aw::TranslateOptions opts;
    opts.defines = {{"ADD_BIAS", "1"}};
    auto tr = asm2aw::translate(gas_data, opts);
    AW_REQUIRE(tr.ok);
    AW_CHECK_EQ(tr.stats.insts_skipped, 0u);
    AW_CHECK(tr.aw_source.find("section(\".rodata\")") != std::string::npos);
    AW_CHECK(tr.aw_source.find("section(\".data\")") != std::string::npos);
    AW_CHECK(tr.aw_source.find("section(\".bss\") = { ..zero }") != std::string::npos);
    AW_CHECK(tr.aw_source.find("add rcx, 7") != std::string::npos);

    std::string err;
    obj::ObjectFile obj;
    bool ok = assemble_aw_source_ex<arch::X86_64>(tr.aw_source, gen::ArchKind::X86_64, "linux",
                                                  gen::AbiKind::sysv64, obj::ObjectFormat::ELF64,
                                                  err, &obj);
    if (!ok) std::fprintf(stderr, "GAS data asm error:\n%s\n%s\n", err.c_str(), tr.aw_source.c_str());
    AW_REQUIRE(ok);
    // Verify msg in .rodata actually contains "Hi!\0*" (5 bytes) and tbl in .data has 8 bytes
    bool found_msg = false;
    bool found_tbl = false;
    for (const auto& ds : obj.data_symbols) {
        if (ds.name == "msg" && ds.section == ".rodata") {
            found_msg = true;
            AW_REQUIRE(ds.bytes.size() == 5u);
            AW_CHECK_EQ(ds.bytes[0], static_cast<uint8_t>('H'));
            AW_CHECK_EQ(ds.bytes[1], static_cast<uint8_t>('i'));
            AW_CHECK_EQ(ds.bytes[2], static_cast<uint8_t>('!'));
            AW_CHECK_EQ(ds.bytes[3], 0u);
            AW_CHECK_EQ(ds.bytes[4], 0x2Au);
        } else if (ds.name == "tbl" && ds.section == ".data") {
            found_tbl = true;
            AW_REQUIRE(ds.bytes.size() == 8u);
            AW_CHECK_EQ(ds.bytes[0], 0x88u);
            AW_CHECK_EQ(ds.bytes[7], 0x11u);
        }
    }
    AW_CHECK(found_msg);
    AW_CHECK(found_tbl);

    // 2. Apple Darwin Mach-O x86-64
    const char* darwin_x64 = R"(
    .section __TEXT,__text,regular,pure_instructions
    .build_version macos, 14, 0
    .globl _darwin_fn
    .private_extern _helper
_darwin_fn:
    cmpq $0, %rdi
    je LBB0_1
    leaq l_str(%rip), %rax
    retq
LBB0_1:
    xorl %eax, %eax
    retq
    .section __TEXT,__cstring,cstring_literals
l_str:
    .asciz "mac"
    .subsections_via_symbols
)";
    auto tr_mac64 = asm2aw::translate(darwin_x64);
    AW_REQUIRE(tr_mac64.ok);
    AW_CHECK_EQ(tr_mac64.stats.insts_skipped, 0u);
    ok = assemble_aw_source_ex<arch::X86_64>(tr_mac64.aw_source, gen::ArchKind::X86_64, "macos",
                                             gen::AbiKind::sysv64, obj::ObjectFormat::MachO64, err);
    if (!ok) std::fprintf(stderr, "Darwin x64 error:\n%s\n%s\n", err.c_str(), tr_mac64.aw_source.c_str());
    AW_REQUIRE(ok);

    // 3. Apple Darwin Mach-O AArch64 (@PAGE / @PAGEOFF + `;` comments + auto apple_arm64 ABI)
    const char* darwin_arm64 = R"(
    .section __TEXT,__text,regular,pure_instructions
    .globl _mac_arm
_mac_arm:
    ; Apple Darwin semicolon comment must not be parsed as instruction
    adrp x0, _mac_tbl@PAGE ; trailing Darwin comment
    add x0, x0, _mac_tbl@PAGEOFF
    ldr x0, [x0]
    ret
    .section __DATA,__data
_mac_tbl:
    .quad 99
    .subsections_via_symbols
)";
    auto tr_mac_arm = asm2aw::translate(darwin_arm64);
    AW_REQUIRE(tr_mac_arm.ok);
    AW_CHECK_EQ(tr_mac_arm.stats.insts_skipped, 0u);
    AW_CHECK(tr_mac_arm.aw_source.find("abi(apple_arm64)") != std::string::npos);
    ok = assemble_aw_source_ex<arch::AArch64>(tr_mac_arm.aw_source, gen::ArchKind::AArch64, "macos",
                                              gen::AbiKind::apple_arm64, obj::ObjectFormat::MachO64,
                                              err);
    if (!ok) std::fprintf(stderr, "Darwin arm64 error:\n%s\n%s\n", err.c_str(), tr_mac_arm.aw_source.c_str());
    AW_REQUIRE(ok);

    // 4. Windows COFF GAS x86-64 (.def / .seh_proc -> auto win64 ABI)
    const char* win_gas = R"(
    .text
    .def win_add; .scl 2; .type 32; .endef
    .globl win_add
    .seh_proc win_add
win_add:
    .seh_endprologue
    leaq (%rcx,%rdx), %rax
    retq
    .seh_endproc
)";
    auto tr_win = asm2aw::translate(win_gas);
    AW_REQUIRE(tr_win.ok);
    AW_CHECK_EQ(tr_win.stats.insts_skipped, 0u);
    AW_CHECK(tr_win.aw_source.find("abi(win64)") != std::string::npos);
    ok = assemble_aw_source_ex<arch::X86_64>(tr_win.aw_source, gen::ArchKind::X86_64, "windows",
                                             gen::AbiKind::win64, obj::ObjectFormat::COFF64, err);
    if (!ok) std::fprintf(stderr, "Win GAS error:\n%s\n%s\n", err.c_str(), tr_win.aw_source.c_str());
    AW_REQUIRE(ok);
}

AW_TEST(asm2aw, nasm_x86_64_roundtrip) {
    const char* nasm = R"(
bits 64
default rel

%define STEP 8
%macro INC_UNTIL_ZERO 1
%%loop:
    add %1, STEP
    dec rcx
    jnz %%loop
%endmacro

section .rodata
msg db "NASM", 0
consts dq 0FFh, $10, 1010b

section .bss
scratch resb 64
zeros times 4 dq 0

section .text
global nasm_demo
extern ext_sink

nasm_demo:
    push rbp
    mov rbp, rsp
    xor eax, eax
    mov rcx, rdi
    test rcx, rcx
    jz short .done
    INC_UNTIL_ZERO rax
.done:
    lea rdx, [rel msg]
    mov r8, qword [consts + 8]
    lock add dword [scratch], r8d
    call ext_sink wrt ..plt
    pop rbp
    ret
)";
    AW_CHECK_EQ(asm2aw::detect_dialect(nasm), asm2aw::Dialect::NasmX86_64);
    auto tr = asm2aw::translate(nasm);
    AW_REQUIRE(tr.ok);
    AW_CHECK_EQ(tr.stats.functions_emitted, 1u);
    AW_CHECK_EQ(tr.stats.insts_skipped, 0u);
    AW_CHECK(tr.aw_source.find("lock_add32") != std::string::npos);
    AW_CHECK(tr.aw_source.find("section(\".rodata\")") != std::string::npos);
    AW_CHECK(tr.aw_source.find("section(\".bss\") = { ..zero }") != std::string::npos);

    std::string err;
    obj::ObjectFile obj;
    bool ok = assemble_aw_source_ex<arch::X86_64>(tr.aw_source, gen::ArchKind::X86_64, "linux",
                                                  gen::AbiKind::sysv64, obj::ObjectFormat::ELF64,
                                                  err, &obj);
    if (!ok) std::fprintf(stderr, "NASM asm error:\n%s\n%s\n", err.c_str(), tr.aw_source.c_str());
    AW_REQUIRE(ok);

    bool found_consts = false;
    for (const auto& ds : obj.data_symbols) {
        if (ds.name == "consts" && ds.section == ".rodata") {
            found_consts = true;
            AW_REQUIRE(ds.bytes.size() == 24u);
            AW_CHECK_EQ(ds.bytes[0], 0xFFu);
            AW_CHECK_EQ(ds.bytes[8], 0x10u);
            AW_CHECK_EQ(ds.bytes[16], 10u);
        }
    }
    AW_CHECK(found_consts);

    // Ensure NASM files with `%include`, wide-spaced `BITS    64`, and English words in comments
    // ("public", "proc") still auto-detect as NASM rather than MASM.
    const char* nasm_with_comments = R"(
; This file is public domain for the proc check
%include "common.inc"
    SECTION     SEG_TEXT
    BITS        64
foo:
    mov rax, rdi
    ret
)";
    AW_CHECK_EQ(asm2aw::detect_dialect(nasm_with_comments), asm2aw::Dialect::NasmX86_64);
}

AW_TEST(asm2aw, masm_x86_64_roundtrip) {
    const char* masm = R"(
PUBLIC win_sum
EXTRN win_sink:PROC

SCALE EQU 8

_RDATA SEGMENT READONLY 'CONST'
ALIGN 16
iv_tbl:
    dd 6A09E667H, 4 dup (4)
_RDATA ENDS

.DATA?
scratch BYTE 32 DUP (?)

_TEXT SEGMENT ALIGN(16) 'CODE'
win_sum PROC FRAME
    push rbp
    .PUSHREG rbp
    mov rbp, rsp
    .SETFRAME rbp, 0
    .ENDPROLOG
    xor eax, eax
    test rcx, rcx
    jz SHORT @F
@@:
    add rax, SCALE
    mov r8d, DWORD PTR [iv_tbl]
    add eax, r8d
    lea r9, scratch
    lock add DWORD PTR [r9], eax
    dec rcx
    jnz @B
@@:
    call win_sink
    pop rbp
    ret
win_sum ENDP
_TEXT ENDS
END
)";
    AW_CHECK_EQ(asm2aw::detect_dialect(masm), asm2aw::Dialect::MasmX86_64);
    auto tr = asm2aw::translate(masm);
    AW_REQUIRE(tr.ok);
    AW_CHECK_EQ(tr.stats.functions_emitted, 1u);
    AW_CHECK_EQ(tr.stats.insts_skipped, 0u);
    AW_CHECK(tr.aw_source.find("abi(win64)") != std::string::npos);
    AW_CHECK(tr.aw_source.find("lock_add32") != std::string::npos);

    std::string err;
    obj::ObjectFile obj;
    bool ok = assemble_aw_source_ex<arch::X86_64>(tr.aw_source, gen::ArchKind::X86_64, "windows",
                                                  gen::AbiKind::win64, obj::ObjectFormat::COFF64,
                                                  err, &obj);
    if (!ok) std::fprintf(stderr, "MASM asm error:\n%s\n%s\n", err.c_str(), tr.aw_source.c_str());
    AW_REQUIRE(ok);

    bool found_iv = false;
    for (const auto& ds : obj.data_symbols) {
        if (ds.name == "iv_tbl" && ds.section == ".rodata") {
            found_iv = true;
            AW_REQUIRE(ds.bytes.size() == 20u);
            AW_CHECK_EQ(ds.bytes[0], 0x67u);
            AW_CHECK_EQ(ds.bytes[3], 0x6Au);
            AW_CHECK_EQ(ds.bytes[4], 4u);
            AW_CHECK_EQ(ds.bytes[16], 4u);
        }
    }
    AW_CHECK(found_iv);
}

AW_TEST(asm2aw, armasm64_windows_roundtrip) {
    const char* armasm = R"(
STEP EQU &10

    AREA |.rdata|, DATA, READONLY
|arm_tbl|
    DCD &11223344, 2_1010
    DCB "WIN", 0

    AREA |.bss|, DATA, NOINIT
arm_buf SPACE 32

    AREA |.text|, CODE, READONLY
    EXPORT |win_arm_sum|
    IMPORT win_arm_sink

    MACRO
$lbl BUMP $reg
$lbl
    add $reg, $reg, #STEP
    MEND

|win_arm_sum| PROC
    stp fp, lr, [sp, #-16]!
    mov fp, sp
    PROLOG_END
    mov x1, #0
    cbz x0, %F1
0
    add x1, x1, x0
    subs x0, x0, #1
    b.ne %B0
1
bump_here BUMP x1
    adrp x2, |arm_tbl|
    add x2, x2, :lo12:|arm_tbl|
    ldr w3, [x2]
    add x0, x1, x3
    bl win_arm_sink
    ldp fp, lr, [sp], #16
    ret
    ENDP

    LEAF_ENTRY win_arm_leaf
    add x0, x0, x1
    ret
    LEAF_END win_arm_leaf

    END
)";
    AW_CHECK_EQ(asm2aw::detect_dialect(armasm), asm2aw::Dialect::ArmAsm64);
    auto tr = asm2aw::translate(armasm);
    AW_REQUIRE(tr.ok);
    AW_CHECK_EQ(tr.stats.functions_emitted, 2u);
    AW_CHECK_EQ(tr.stats.insts_skipped, 0u);
    AW_CHECK(tr.aw_source.find("abi(win_arm64)") != std::string::npos);
    AW_CHECK(tr.aw_source.find("add x1, x1, #16") != std::string::npos);

    std::string err;
    obj::ObjectFile obj;
    bool ok = assemble_aw_source_ex<arch::AArch64>(tr.aw_source, gen::ArchKind::AArch64, "windows",
                                                   gen::AbiKind::win_arm64, obj::ObjectFormat::COFF64,
                                                   err, &obj);
    if (!ok) std::fprintf(stderr, "armasm64 asm error:\n%s\n%s\n", err.c_str(), tr.aw_source.c_str());
    AW_REQUIRE(ok);

    bool found_tbl = false;
    for (const auto& ds : obj.data_symbols) {
        if (ds.name == "arm_tbl" && ds.section == ".rodata") {
            found_tbl = true;
            AW_REQUIRE(ds.bytes.size() == 12u);
            AW_CHECK_EQ(ds.bytes[0], 0x44u);
            AW_CHECK_EQ(ds.bytes[3], 0x11u);
            AW_CHECK_EQ(ds.bytes[4], 10u);
            AW_CHECK_EQ(ds.bytes[8], static_cast<uint8_t>('W'));
        }
    }
    AW_CHECK(found_tbl);
}

AW_TEST(asm2aw, review_hardening_and_adversarial) {
    // 1. ConstExprParser edge cases: 0Bh hex, GAS 1b rejection, short-circuit &&/||, bitwise NOT, :def:, >>
    StringMap<int64_t> consts;
    consts["defined_one"] = 1;
    int64_t val = 0;
    AW_REQUIRE(asm2aw::eval_const_expr("0Bh + 0B8h", consts, asm2aw::ExprSyntax::Masm, val));
    AW_CHECK_EQ(val, 0x0B + 0xB8);
    AW_CHECK(!asm2aw::eval_const_expr("1b", consts, asm2aw::ExprSyntax::Gas, val));
    AW_REQUIRE(asm2aw::eval_const_expr("!defined(UNDEF_SYM) || UNDEF_SYM == 0", consts, asm2aw::ExprSyntax::Gas, val));
    AW_CHECK_EQ(val, 1);
    AW_REQUIRE(asm2aw::eval_const_expr("0 && (1 / 0)", consts, asm2aw::ExprSyntax::Gas, val));
    AW_CHECK_EQ(val, 0);
    AW_REQUIRE(asm2aw::eval_const_expr("NOT 15", consts, asm2aw::ExprSyntax::Masm, val));
    AW_CHECK_EQ(val, -16);
    AW_REQUIRE(asm2aw::eval_const_expr(":def:DEFINED_ONE", consts, asm2aw::ExprSyntax::ArmAsm, val));
    AW_CHECK_EQ(val, 1);
    AW_REQUIRE(asm2aw::eval_const_expr("(-4) >> 1", consts, asm2aw::ExprSyntax::Gas, val));
    AW_CHECK_EQ(val, -2);

    // 2. PreprocessResult SSO move/copy safety
    asm2aw::TranslateOptions no_def;
    auto pp_sso = asm2aw::preprocess_source("#define X 1\nnop\n", asm2aw::Dialect::GasAttX86_64, no_def);
    asm2aw::PreprocessResult pp_moved(std::move(pp_sso));
    asm2aw::PreprocessResult pp_copied(pp_moved);
    AW_CHECK(pp_moved.text.find("nop") != std::string_view::npos);
    AW_CHECK(pp_copied.text.find("nop") != std::string_view::npos);

    // 3. NASM %imacro uppercase + %idefine + %10 + ARM $param. concat + #undef _WIN64
    const char* nasm_icase = R"(
%idefine MYREG rax
%imacro DO_TEN 10
    add myreg, %10
%endmacro
DO_TEN 1, 2, 3, 4, 5, 6, 7, 8, 9, 42
)";
    auto pp_ni = asm2aw::preprocess_source(nasm_icase, asm2aw::Dialect::NasmX86_64, no_def);
    AW_CHECK(pp_ni.text.find("add rax, 42") != std::string_view::npos);

    const char* arm_concat = R"(
    MACRO
    MK $p
$p.end
    nop
    MEND
    MK loop_
)";
    auto pp_ac = asm2aw::preprocess_source(arm_concat, asm2aw::Dialect::ArmAsm64, no_def);
    AW_CHECK(pp_ac.text.find("loop_end") != std::string_view::npos);

    const char* masm_undef = "#undef _WIN64\nIFDEF _WIN64\n  nop\nENDIF\n";
    auto pp_mu = asm2aw::preprocess_source(masm_undef, asm2aw::Dialect::MasmX86_64, no_def);
    AW_CHECK(pp_mu.text.find("nop") == std::string_view::npos);

    // 4. Preprocessor DoS resistance (macro bomb + nested empty .rept)
    const char* bomb = R"(
#define A 12345678901234567890123456789012345678901234567890
#define B A A A A A A A A A A A A A A A A A A A A
#define C B B B B B B B B B B B B B B B B B B B B
#define D C C C C C C C C C C C C C C C C C C C C
D D D D D D D D D D
)";
    auto pp_bomb = asm2aw::preprocess_source(bomb, asm2aw::Dialect::GasAttX86_64, no_def);
    AW_CHECK(pp_bomb.truncated);

    const char* empty_rept = ".rept 16384\n.rept 16384\n.equ x, 1\n.endr\n.endr\n";
    auto pp_rept = asm2aw::preprocess_source(empty_rept, asm2aw::Dialect::GasAttX86_64, no_def);
    AW_CHECK(pp_rept.truncated);

    // 5. Data section overflow/relocation/DoS safety
    const char* gas_big_data = R"(
    .data
big_gap:
    .zero 70000
    .byte 0x42
huge_fill:
    .fill 0x2000000000000001, 8, 1
comma_chr:
    .byte ',', 0
    .text
    .globl f_dat
f_dat:
    leaq f_dat(%rip), %rax
    movq (4+8)(%rbp), %rcx
    movq big_gap - 8(%rip), %rdx
    retq
)";
    AW_CHECK_EQ(asm2aw::detect_dialect(gas_big_data), asm2aw::Dialect::GasAttX86_64);
    auto tr_gd = asm2aw::translate(gas_big_data);
    AW_REQUIRE(tr_gd.ok);
    AW_CHECK_EQ(tr_gd.stats.insts_skipped, 0u);
    AW_CHECK(tr_gd.aw_source.find("big_gap: [u8 : 70001] section(\".data\") = { ..zero }") != std::string::npos);
    AW_CHECK(tr_gd.aw_source.find("dat_f_dat") == std::string::npos);
    AW_CHECK(tr_gd.aw_source.find("[rbp + 12]") != std::string::npos);

    // 6. GAS Intel GCC forms (`DWORD PTR sym[rip]`, `[rbp + 4*8]`, `[rbp + (4+8)]`)
    const char* gas_intel_gcc = R"(
    .intel_syntax noprefix
    .data
g_var:
    .long 7
    .text
    .globl gcc_intel
gcc_intel:
    mov eax, DWORD PTR g_var[rip]
    mov rcx, QWORD PTR [rbp + 4*8]
    mov rdx, QWORD PTR [rbp + (4+8)]
    ret
)";
    auto tr_gi = asm2aw::translate(gas_intel_gcc);
    AW_REQUIRE(tr_gi.ok);
    AW_CHECK_EQ(tr_gi.stats.insts_skipped, 0u);
    std::string err;
    AW_REQUIRE(assemble_aw_source<arch::X86_64>(tr_gi.aw_source, gen::ArchKind::X86_64,
                                                gen::AbiKind::sysv64, err));

    // 7. GAS AArch64 `adrp x0, .LC0` + `add x0, x0, #:lo12:.LC0`
    const char* arm_lc0 = R"(
    .section .rodata
.LC0:
    .asciz "hello"
    .text
    .globl get_lc0
get_lc0:
    adrp x0, .LC0
    add x0, x0, #:lo12:.LC0
    ret
)";
    auto tr_lc0 = asm2aw::translate(arm_lc0);
    AW_REQUIRE(tr_lc0.ok);
    AW_CHECK_EQ(tr_lc0.stats.insts_skipped, 0u);
    AW_REQUIRE(assemble_aw_source<arch::AArch64>(tr_lc0.aw_source, gen::ArchKind::AArch64,
                                                 gen::AbiKind::aapcs64, err));

    // 8. armasm64 adversarial `||` empty label + out-of-range `ldp` + `dmb ish` + `AREA |decode_tbl|`
    const char* arm_adv = R"(
    AREA |my_decode_tbl|, DATA, READONLY
tbl DCD 1, 2
    AREA |.text|, CODE, READONLY
||
||:
    EXPORT arm_ok
arm_ok PROC
    dmb ish
    ldp x29, x30, [sp], #1000
    ret
    ENDP
    END
)";
    auto tr_aa = asm2aw::translate(arm_adv);
    AW_REQUIRE(tr_aa.ok);
    AW_CHECK(tr_aa.aw_source.find("dmb_ish") != std::string::npos);
    AW_CHECK(tr_aa.aw_source.find("tbl: [u8 : 8] section(\".rodata\")") != std::string::npos);
    AW_CHECK_EQ(tr_aa.stats.insts_skipped, 1u);  // out-of-range ldp #1000 rejected cleanly
    AW_REQUIRE(assemble_aw_source_ex<arch::AArch64>(tr_aa.aw_source, gen::ArchKind::AArch64, "windows",
                                                    gen::AbiKind::win_arm64, obj::ObjectFormat::COFF64, err));

    // 9. NASM & MASM safety: `[rbp - -8]`, `rep bsf`, `wrt ..gotpcrel`, `SECTION SEG_TEXT`, `STRUCT`, nested DUP
    const char* nasm_safety = R"(
bits 64
default rel
struc MyS
    .a resq 1
endstruc
SECTION SEG_TEXT
global nasm_s
nasm_s:
    mov rax, [rbp - -8]
    rep bsf rcx, rdi
    mov rdx, [rel ext_g wrt ..gotpcrel]
    ret
)";
    AW_CHECK_EQ(asm2aw::detect_dialect(nasm_safety), asm2aw::Dialect::NasmX86_64);
    auto tr_ns = asm2aw::translate(nasm_safety);
    AW_REQUIRE(tr_ns.ok);
    AW_CHECK_EQ(tr_ns.stats.functions_emitted, 1u);
    AW_CHECK_EQ(tr_ns.stats.insts_translated, 2u);  // mov [rbp + 8], ret
    AW_CHECK_EQ(tr_ns.stats.insts_skipped, 2u);     // rep bsf, wrt ..gotpcrel
    AW_CHECK(tr_ns.aw_source.find("[rbp + 8]") != std::string::npos);

    const char* masm_safety = R"(
Ctx STRUCT
    f0 QWORD ?
Ctx ENDS
COMMENT *
    ignored block comment with bad tokens
*
.DATA
huge_dup DB 4096 DUP (4096 DUP (0, 0))
_TEXT SEGMENT 'CODE'
masm_s PROC
    mov rax, [rbp][rsi]
    add rax, [rbp] + 8
    mov rcx, [rbp - -8]
    rep bsf rdx, rcx
    ret
masm_s ENDP
_TEXT ENDS
END
)";
    auto tr_ms = asm2aw::translate(masm_safety);
    AW_REQUIRE(tr_ms.ok);
    AW_CHECK_EQ(tr_ms.stats.insts_translated, 4u);
    AW_CHECK_EQ(tr_ms.stats.insts_skipped, 1u);  // rep bsf
    AW_CHECK(tr_ms.aw_source.find("[rbp + 8]") != std::string::npos);
}

AW_TEST(asm2aw, preprocess_includes_and_undefines) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path tmp = fs::temp_directory_path(ec) / "asmwise_inc_unit_test";
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp / "inc", ec);

    {
        std::ofstream f(tmp / "inc" / "defs.inc");
        f << "%define INC_VAL 33\n%macro BUMP 1\n  add %1, INC_VAL\n%endmacro\n";
    }
    {
        std::ofstream f(tmp / "inc" / "gas_hdr.h");
        f << "#define GAS_CONST 19\n";
    }
    {
        // Self-including cycle must terminate cleanly at kMaxIncludeDepth
        std::ofstream f(tmp / "inc" / "cycle.inc");
        f << "%include \"cycle.inc\"\n";
    }

    // 1. NASM `%include` via `-I`
    asm2aw::TranslateOptions nopts;
    nopts.dialect = asm2aw::Dialect::NasmX86_64;
    nopts.include_dirs.push_back((tmp / "inc").string());
    const char* nasm_src = R"(
bits 64
%include "defs.inc"
section .text
global inc_fn
inc_fn:
    mov rax, rdi
    BUMP rax
    ret
)";
    auto tr_n = asm2aw::translate(nasm_src, nopts);
    AW_REQUIRE(tr_n.ok);
    AW_CHECK_EQ(tr_n.stats.insts_skipped, 0u);
    AW_CHECK(tr_n.aw_source.find("add rax, 33") != std::string::npos);

    // 2. GAS `#include` + missing `<sys/nonexistent.h>` clean skip + `-U__ELF__`
    asm2aw::TranslateOptions gopts;
    gopts.dialect = asm2aw::Dialect::GasAttX86_64;
    gopts.include_dirs.push_back((tmp / "inc").string());
    gopts.undefines.push_back("__ELF__");
    const char* gas_src = R"(
#include <sys/nonexistent_header_xyz.h>
#include "gas_hdr.h"
    .text
    .globl inc_gas
inc_gas:
#ifdef __ELF__
    subq $99, %rax
#else
    addq $GAS_CONST, %rax
#endif
    retq
)";
    auto tr_g = asm2aw::translate(gas_src, gopts);
    AW_REQUIRE(tr_g.ok);
    AW_CHECK_EQ(tr_g.stats.insts_skipped, 0u);
    AW_CHECK(tr_g.aw_source.find("add rax, 19") != std::string::npos);
    AW_CHECK(tr_g.aw_source.find("sub rax, 99") == std::string::npos);

    // 3. Cyclic include terminates cleanly without hanging or crashing
    auto pp_cyc = asm2aw::preprocess_source("%include \"cycle.inc\"\nnop\n",
                                            asm2aw::Dialect::NasmX86_64, nopts);
    AW_CHECK(pp_cyc.text.find("nop") != std::string_view::npos);

    fs::remove_all(tmp, ec);
}

AW_TEST(asm2aw, os_as_cli_flags_and_dropin_assembly) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path tmp = fs::temp_directory_path(ec) / "asmwise_as_cli_test";
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp / "inc", ec);

    auto run_argv = [](std::initializer_list<std::string> args) {
        std::vector<std::string> storage(args);
        std::vector<char*> ptrs;
        ptrs.reserve(storage.size());
        for (auto& s : storage) ptrs.push_back(s.data());
        return driver::run_cli(static_cast<int>(ptrs.size()), ptrs.data());
    };

    // 1. Version & 32-bit rejection
    AW_CHECK_EQ(run_argv({"asmwise", "--version"}), 0);
    AW_CHECK_EQ(run_argv({"asmwise", "-V"}), 0);
    AW_CHECK_EQ(run_argv({"asmwise", "--32"}), 2);
    AW_CHECK_EQ(run_argv({"asmwise", "-arch", "i386"}), 2);

    // 2. GNU `as` drop-in assembly of a `.S` file with standard OS `as` flags
    {
        std::ofstream h(tmp / "inc" / "mydefs.h");
        h << "#define BONUS 5\n";
        std::ofstream s(tmp / "hello.S");
        s << "#include \"mydefs.h\"\n"
             ".text\n"
             ".globl add_vals\n"
             "add_vals:\n"
             "  movq %rdi, %rax\n"
             "  addq $STEP, %rax\n"
             "  addq $BONUS, %rax\n"
             "  retq\n";
    }
    fs::path out_o = tmp / "hello.o";
    int rc = run_argv({
        "as", "--64", "-g", "--gdwarf-5", "--noexecstack", "-march=x86-64",
        "-mtune=generic", "-Qy", "-L", "-f", "--defsym", "STEP=12",
        "-I" + (tmp / "inc").string(),
        "-o" + out_o.string(),
        (tmp / "hello.S").string(),
    });
    AW_CHECK_EQ(rc, 0);
    AW_CHECK(fs::is_regular_file(out_o, ec) && fs::file_size(out_o, ec) > 0);

    // 3. Drop-in assembly of NASM `.nasm`, MASM `.asm`, and AArch64 `.s` (`-arch arm64`)
    {
        std::ofstream nf(tmp / "demo.nasm");
        nf << "bits 64\nsection .text\nglobal n_fn\nn_fn:\n  mov rax, rdi\n  ret\n";
        std::ofstream mf(tmp / "win.asm");
        mf << "_TEXT SEGMENT 'CODE'\nPUBLIC w_fn\nw_fn PROC\n  mov rax, rcx\n  ret\nw_fn ENDP\n_TEXT ENDS\nEND\n";
        std::ofstream af(tmp / "arm.s");
        af << ".text\n.globl a_fn\na_fn:\n  add x0, x0, x1\n  ret\n";
    }
    AW_CHECK_EQ(run_argv({"asmwise", "-o", (tmp / "demo.o").string(), (tmp / "demo.nasm").string()}), 0);
    AW_CHECK(fs::is_regular_file(tmp / "demo.o", ec) && fs::file_size(tmp / "demo.o", ec) > 0);

    AW_CHECK_EQ(run_argv({"asmwise", "-o", (tmp / "win.obj").string(), (tmp / "win.asm").string()}), 0);
    AW_CHECK(fs::is_regular_file(tmp / "win.obj", ec) && fs::file_size(tmp / "win.obj", ec) > 0);

    AW_CHECK_EQ(run_argv({"asmwise", "-arch", "arm64", "-o", (tmp / "arm.o").string(),
                          (tmp / "arm.s").string()}), 0);
    AW_CHECK(fs::is_regular_file(tmp / "arm.o", ec) && fs::file_size(tmp / "arm.o", ec) > 0);

    // 4. `--fatal-warnings` promotes W0001 partial-register warning to exit code 1; `-W` suppresses (even with --fatal-warnings)
    {
        std::ofstream wf(tmp / "warn.aw");
        wf << "pub fn w() abi(sysv64) unchecked(all) {\n    mov al, 7\n    ret\n}\n";
    }
    AW_CHECK_EQ(run_argv({"asmwise", "--target=x86_64-linux-elf", "--fatal-warnings", "--check",
                          (tmp / "warn.aw").string()}), 1);
    AW_CHECK_EQ(run_argv({"asmwise", "--target=x86_64-linux-elf", "-W", "--fatal-warnings", "--check",
                          (tmp / "warn.aw").string()}), 0);

    // 5. Directory input cleanly errors (never attempts 8 EiB resize), bare `-D` never steals `-march=...`,
    //    and `-arch arm64` hints AArch64 even on tie-scoring minimal input (`sub x2, x3, x4; ret`)
    AW_CHECK(run_argv({"asmwise", "--check-syntax", tmp.string()}) != 0);
    AW_CHECK_EQ(run_argv({"as", "-D", "-march=x86-64", "-o", (tmp / "d_ok.o").string(),
                          (tmp / "demo.nasm").string()}), 0);
    {
        std::ofstream min_arm(tmp / "min_arm.s");
        min_arm << "foo:\n  sub x2, x3, x4\n  ret\n";
    }
    AW_CHECK_EQ(run_argv({"asmwise", "-arch", "arm64", "-o", (tmp / "min_arm.o").string(),
                          (tmp / "min_arm.s").string()}), 0);

    fs::remove_all(tmp, ec);
}
