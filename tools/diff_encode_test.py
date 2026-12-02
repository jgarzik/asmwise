#!/usr/bin/env python3
"""Differential byte-for-byte encoding oracle comparing asmwise vs llvm-mc."""

import argparse
import re
import shutil
import subprocess
import sys


X86_64_CASES = [
    ("mov rax, rdi", "mov rax, rdi"),
    ("mov r12, r15", "mov r12, r15"),
    ("mov eax, ebx", "mov eax, ebx"),
    ("mov r8d, r9d", "mov r8d, r9d"),
    ("mov ax, bx", "mov ax, bx"),
    ("mov al, bl", "mov al, bl"),
    ("mov sil, dil", "mov sil, dil"),
    ("mov rax, 0x12345678", "mov rax, 0x12345678"),
    ("mov eax, 42", "mov eax, 42"),
    ("mov r10, 0x1122334455667788", "movabs r10, 0x1122334455667788"),
    ("mov [rbp - 8], rdi", "mov qword ptr [rbp - 8], rdi"),
    ("mov rax, [rdi + rsi*8 + 16]", "mov rax, qword ptr [rdi + rsi*8 + 16]"),
    ("mov [rsp + 24], r12", "mov qword ptr [rsp + 24], r12"),
    ("mov eax, [r13]", "mov eax, dword ptr [r13]"),
    ("movzx rax, byte [rdi]", "movzx rax, byte ptr [rdi]"),
    ("movzx eax, word [rsi + 4]", "movzx eax, word ptr [rsi + 4]"),
    ("movsx rax, byte [rdi]", "movsx rax, byte ptr [rdi]"),
    ("movsxd rax, dword [rdi]", "movsxd rax, dword ptr [rdi]"),
    ("lea rax, [rdi + rsi*4 + 32]", "lea rax, [rdi + rsi*4 + 32]"),
    ("push rbp", "push rbp"),
    ("push r15", "push r15"),
    ("pop r12", "pop r12"),
    ("leave", "leave"),
    ("add rax, rbx", "add rax, rbx"),
    ("add rsp, 32", "add rsp, 32"),
    ("sub rsp, 64", "sub rsp, 64"),
    ("sub rax, 0x1234", "sub rax, 0x1234"),
    ("cmp rax, rcx", "cmp rax, rcx"),
    ("cmp eax, 10", "cmp eax, 10"),
    ("and rax, rdx", "and rax, rdx"),
    ("or r8, r9", "or r8, r9"),
    ("xor eax, eax", "xor eax, eax"),
    ("xor r11, r11", "xor r11, r11"),
    ("test rax, rax", "test rax, rax"),
    ("test rdi, 0xFF", "test rdi, 0xFF"),
    ("inc rax", "inc rax"),
    ("dec rcx", "dec rcx"),
    ("neg rdx", "neg rdx"),
    ("not rsi", "not rsi"),
    ("imul rax, rbx", "imul rax, rbx"),
    ("imul rax, rbx, 7", "imul rax, rbx, 7"),
    ("shl rax, 3", "shl rax, 3"),
    ("shr rbx, cl", "shr rbx, cl"),
    ("sar rcx, 4", "sar rcx, 4"),
    ("popcnt rax, rdi", "popcnt rax, rdi"),
    ("bswap rax", "bswap rax"),
    ("cmove rax, rbx", "cmove rax, rbx"),
    ("cmovl r8, r9", "cmovl r8, r9"),
    ("sete al", "sete al"),
    ("setne dil", "setne dil"),
    ("addsd xmm0, xmm1", "addsd xmm0, xmm1"),
    ("subsd xmm2, xmm3", "subsd xmm2, xmm3"),
    ("mulsd xmm4, xmm5", "mulsd xmm4, xmm5"),
    ("divsd xmm0, xmm7", "divsd xmm0, xmm7"),
    ("ucomisd xmm0, xmm1", "ucomisd xmm0, xmm1"),
    ("cvtsi2sd xmm0, rax", "cvtsi2sd xmm0, rax"),
    ("cvttsd2si rax, xmm0", "cvttsd2si rax, xmm0"),
    ("xchg [rdi], rax", "xchg qword ptr [rdi], rax"),
    ("lock_add [rdi], rax", "lock add qword ptr [rdi], rax"),
    ("lock_cmpxchg [rdi], rbx", "lock cmpxchg qword ptr [rdi], rbx"),
    ("mfence", "mfence"),
    ("nop", "nop"),
    ("ret", "ret"),
    ("syscall", "syscall"),
    ("cqo", "cqo"),
    ("endbr64", "endbr64"),
]

AARCH64_CASES = [
    ("add x0, x1, x2", "add x0, x1, x2"),
    ("add w0, w1, w2", "add w0, w1, w2"),
    ("add sp, sp, #32", "add sp, sp, #32"),
    ("sub sp, sp, #64", "sub sp, sp, #64"),
    ("subs x3, x4, #10", "subs x3, x4, #10"),
    ("cmp x0, x1", "cmp x0, x1"),
    ("cmp x0, #0", "cmp x0, #0"),
    ("and x0, x1, x2", "and x0, x1, x2"),
    ("orr x5, x6, x7", "orr x5, x6, x7"),
    ("eor x8, x9, x10", "eor x8, x9, x10"),
    ("mvn x0, x1", "mvn x0, x1"),
    ("neg x2, x3", "neg x2, x3"),
    ("mov x0, x1", "mov x0, x1"),
    ("mov w0, w1", "mov w0, w1"),
    ("mov x29, sp", "mov x29, sp"),
    ("mov x0, #42", "mov x0, #42"),
    ("movz x0, #0x1234, lsl #16", "movz x0, #0x1234, lsl #16"),
    ("movk x0, #0x5678, lsl #32", "movk x0, #0x5678, lsl #32"),
    ("mul x0, x1, x2", "mul x0, x1, x2"),
    ("madd x0, x1, x2, x3", "madd x0, x1, x2, x3"),
    ("sdiv x0, x1, x2", "sdiv x0, x1, x2"),
    ("udiv x0, x1, x2", "udiv x0, x1, x2"),
    ("lsl x0, x1, #4", "lsl x0, x1, #4"),
    ("lsr x0, x1, #8", "lsr x0, x1, #8"),
    ("asr x0, x1, #12", "asr x0, x1, #12"),
    ("clz x0, x1", "clz x0, x1"),
    ("rbit x0, x1", "rbit x0, x1"),
    ("rev x0, x1", "rev x0, x1"),
    ("ldr x0, [x1, #16]", "ldr x0, [x1, #16]"),
    ("str x0, [x1, #24]", "str x0, [x1, #24]"),
    ("ldr w2, [x3, #4]", "ldr w2, [x3, #4]"),
    ("ldrb w0, [x1, #1]", "ldrb w0, [x1, #1]"),
    ("stp x29, x30, [sp, #-16]!", "stp x29, x30, [sp, #-16]!"),
    ("ldp x29, x30, [sp], #16", "ldp x29, x30, [sp], #16"),
    ("br x16", "br x16"),
    ("blr x8", "blr x8"),
    ("ret", "ret"),
    ("fadd d0, d1, d2", "fadd d0, d1, d2"),
    ("fsub d3, d4, d5", "fsub d3, d4, d5"),
    ("fmul d0, d1, d2", "fmul d0, d1, d2"),
    ("fdiv d0, d1, d2", "fdiv d0, d1, d2"),
    ("scvtf d0, x0", "scvtf d0, x0"),
    ("fcvtzs x0, d0", "fcvtzs x0, d0"),
    ("ldar x0, [x1]", "ldar x0, [x1]"),
    ("stlr x0, [x1]", "stlr x0, [x1]"),
    ("ldaddal x0, x1, [x2]", "ldaddal x0, x1, [x2]"),
    ("dmb_ish", "dmb ish"),
    ("nop", "nop"),
    ("svc #0", "svc #0"),
]


def llvm_mc_hex(triple: str, asm_line: str, extra: list[str]) -> str:
    cmd = ["llvm-mc", f"-triple={triple}", "-show-encoding"] + extra
    res = subprocess.run(cmd, input=asm_line + "\n", text=True, capture_output=True, check=True)
    m = re.search(r"encoding:\s*\[([^\]]+)\]", res.stdout)
    if not m:
        raise RuntimeError(f"Could not parse llvm-mc output for '{asm_line}': {res.stdout}")
    parts = [p.strip() for p in m.group(1).split(",")]
    return "".join(f"{int(p, 16):02x}" for p in parts)


def asmwise_hex(bin_path: str, target: str, aw_line: str) -> str:
    res = subprocess.run(
        [bin_path, "--target", target, "--encode-hex", aw_line],
        text=True, capture_output=True, check=True,
    )
    return res.stdout.strip().lower()


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", required=True)
    args = ap.parse_args()

    if not shutil.which("llvm-mc"):
        print("[SKIP] diff_encode_test: llvm-mc not found in PATH")
        return 0

    failures = 0
    total = 0

    for aw_line, mc_line in X86_64_CASES:
        total += 1
        got = asmwise_hex(args.bin, "x86_64-linux-elf", aw_line)
        exp = llvm_mc_hex("x86_64-unknown-linux-gnu", mc_line, ["-x86-asm-syntax=intel"])
        if got != exp:
            print(f"[DIFF FAIL] x86_64 '{aw_line}': asmwise={got} llvm-mc={exp}", file=sys.stderr)
            failures += 1

    for aw_line, mc_line in AARCH64_CASES:
        total += 1
        got = asmwise_hex(args.bin, "aarch64-linux-elf", aw_line)
        exp = llvm_mc_hex("aarch64-unknown-linux-gnu", mc_line, ["-mattr=+lse"])
        if got != exp:
            print(f"[DIFF FAIL] aarch64 '{aw_line}': asmwise={got} llvm-mc={exp}", file=sys.stderr)
            failures += 1

    print(f"[DIFF] {total - failures}/{total} encodings matched llvm-mc byte-for-byte")
    return 1 if failures else 0


if __name__ == "__main__":
    raise SystemExit(main())
