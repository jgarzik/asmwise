#!/usr/bin/env python3
"""Benchmark & large-corpus stress harness for asmwise + asm2aw.

Generates deterministic large synthetic .aw workloads (x86-64 & aarch64),
compiler-generated assembly workloads (via clang++/g++ -S -> asm2aw -> asmwise),
and optionally translates external human-written .s/.S corpora (kept outside git
in build/bench-corpus/).

Supports saving a baseline JSON (timings, peak RSS, and SHA-256 of emitted .o
files) and comparing subsequent runs for speedup and byte-for-byte equivalence.
"""

from __future__ import annotations

import argparse
import glob
import hashlib
import json
import os
import platform
import re
import shutil
import statistics
import subprocess
import sys
import time
from pathlib import Path


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while chunk := f.read(65536):
            h.update(chunk)
    return h.hexdigest()


def count_lines(path: Path) -> int:
    with path.open("rb") as f:
        return sum(1 for _ in f)


def gen_x86_large_cfg(out_path: Path, num_funcs: int = 20, num_blocks: int = 150) -> None:
    """Large CFG workload exercising all 7 static verifiers, flags, loops, and branch relaxation."""
    lines: list[str] = [
        "// Synthetic large-CFG x86-64 benchmark (verifiers, flags, locks, ownership, branch relaxation)\n",
        "struct Node layout(explicit) {\n",
        "    next: u64 @ 0\n",
        "    val:  u64 @ 8\n",
        "    tag:  u32 @ 16\n",
        "    pad:  u32 @ 20\n",
        "    guarded(node_lock) {\n",
        "        count: u64 @ 24\n",
        "    }\n",
        "}\n",
        "static_assert sizeof(Node) == 32\n",
        "extern fn ext_work(x: u64 @ rdi) -> i64 @ rax abi(sysv64) fails(rax <s 0) must_check\n",
        "extern fn lock_node() abi(sysv64) acquires(node_lock)\n",
        "extern fn unlock_node() abi(sysv64) releases(node_lock)\n",
        "extern fn alloc_node() -> owned<Node> @ rax abi(sysv64) fails(rax == 0) must_check\n",
        "extern fn free_node(p: consume<Node> @ rdi) abi(sysv64)\n\n",
    ]

    for fi in range(num_funcs):
        lines.append(
            f"pub fn cfg_fn_{fi}(p: ptr<Node> @ rdi, n: u64 @ rsi) -> u64 @ rax abi(sysv64) frame(auto) {{\n"
        )
        lines.append("    local acc: u64\n")
        lines.append("    local saved_p: u64\n")
        lines.append("    local saved_n: u64\n")
        lines.append("    mov [saved_p], p\n")
        lines.append("    mov [saved_n], n\n")
        lines.append("    zero rax\n")
        lines.append("    mov [acc], rax\n")
        lines.append("    mov rcx, n\n")
        lines.append("    mov rdx, 1\n")
        lines.append("    mov r8, 3\n")
        lines.append("    mov r9, 7\n")
        lines.append("    call lock_node()\n")
        lines.append("    mov rdi, [saved_p]\n")
        lines.append("    mov rdx, 1\n")
        lines.append("    add [rdi + 24], rdx\n")
        lines.append("    call unlock_node()\n")
        lines.append("    call alloc_node() else .alloc_fail\n")
        lines.append("    reg tmp_node: owned<Node> = rax\n")
        lines.append("    call free_node(tmp_node)\n")
        lines.append("    mov rax, [acc]\n")
        lines.append("    mov rcx, [saved_n]\n")
        lines.append("    mov rdx, 5\n")
        lines.append("    mov r8, 11\n")
        lines.append("    mov r9, 13\n")
        for bi in range(num_blocks):
            lines.append(f".B{bi}:\n")
            lines.append("    add rax, rcx\n")
            lines.append("    xor rdx, r8\n")
            lines.append("    add r8, r9\n")
            lines.append("    sub r9, 1\n")
            lines.append("    imul rdx, rdx, 3\n")
            lines.append("    add rax, rdx\n")
            lines.append("    shr rdx, 1\n")
            lines.append("    or rax, 1\n")
            lines.append(f"    cmp rcx, {bi + 1} -> f_{bi}\n")
            nxt = f".B{bi + 1}" if bi + 1 < num_blocks else ".done"
            lines.append(f"    je f_{bi}, {nxt}\n")
            lines.append("    add [acc], rax\n")
            if bi % 25 == 24:
                lines.append("    dec rcx\n")
                lines.append("    cmp rcx, 0\n")
                lines.append(f"    jne .B{bi - 4}\n")
        lines.append(".done:\n")
        lines.append("    mov rdi, rax\n")
        lines.append("    call ext_work(rdi) else .alloc_fail\n")
        lines.append("    add rax, [acc]\n")
        lines.append("    return\n")
        lines.append(".alloc_fail:\n")
        lines.append("    zero rax\n")
        lines.append("    return\n")
        lines.append("}\n\n")

    out_path.write_text("".join(lines), encoding="utf-8")


def gen_x86_many_fns(out_path: Path, num_structs: int = 80, num_fns: int = 1600) -> None:
    """Many small functions + structs + sizeof/offsetof + macros + comptime for + auto regalloc."""
    lines: list[str] = [
        "// Synthetic many-functions / sema / comptime / macro / regalloc benchmark\n",
        "macro mix_step(a: reg, b: reg) clobbers(flags) {\n",
        "    add a, b\n",
        "    xor b, a\n",
        "    add a, 7\n",
        "}\n\n",
    ]

    for si in range(num_structs):
        lines.append(f"pub struct Rec_{si} layout(explicit) {{\n")
        lines.append("    f0: u64 @ 0\n")
        lines.append("    f1: u64 @ 8\n")
        lines.append("    f2: u32 @ 16\n")
        lines.append("    f3: u32 @ 20\n")
        lines.append("}\n")
        lines.append(f"static_assert sizeof(Rec_{si}) == 24\n")
        lines.append(f"static_assert offsetof(Rec_{si}, f2) == 16\n\n")

    lines.append("static g_seeds: u64[8] = { 1, 2, 3, 4, 5, 6, 7, 8 }\n\n")

    for fi in range(num_fns):
        si = fi % num_structs
        lines.append(
            f"pub fn fn_{fi}(a: u64 @ rdi, b: u64 @ rsi) -> u64 @ rax abi(sysv64) frame(auto) {{\n"
        )
        lines.append("    local slot: u64\n")
        lines.append("    reg t0: u64 = auto(caller_saved)\n")
        lines.append("    reg t1: u64 = auto(caller_saved)\n")
        lines.append("    mov t0, a\n")
        lines.append("    mov t1, b\n")
        lines.append(f"    add t0, sizeof(Rec_{si})\n")
        lines.append(f"    add t1, offsetof(Rec_{si}, f1)\n")
        lines.append("    mix_step t0, t1\n")
        lines.append("    mix_step t1, t0\n")
        lines.append("    mov [slot], t0\n")
        if fi > 0 and fi % 4 == 0:
            callee = f"fn_{fi - 1}"
            lines.append(f"    call {callee}(t0, t1)\n")
            lines.append("    add rax, [slot]\n")
        else:
            lines.append("    mov rax, [slot]\n")
            lines.append("    add rax, t1\n")
        if fi % 20 == 0:
            lines.append(f"    comptime for f in fields(Rec_{si}) {{\n")
            lines.append("        add rax, f.offset\n")
            lines.append("    }\n")
        lines.append("    return\n")
        lines.append("}\n\n")

    out_path.write_text("".join(lines), encoding="utf-8")


def gen_x86_hot_loop(out_path: Path, num_funcs: int = 40, insts_per_fn: int = 2500) -> None:
    """100k-instruction x86-64 throughput benchmark (lexer, parser, MIR, encoder, LLVM MC)."""
    lines: list[str] = [
        "// Synthetic 100k-instruction x86-64 throughput benchmark\n",
        "static g_const_pool: u64 = 42\n\n",
    ]
    pattern = [
        "    add rax, rdi\n",
        "    xor rsi, rdx\n",
        "    sub rcx, 3\n",
        "    lea r8, [rdi + rsi*4 + 16]\n",
        "    mov r9, [rbp - 8]\n",
        "    add r9, r8\n",
        "    mov [rbp - 16], r9\n",
        "    imul r10, rdx, 13\n",
        "    or rax, r10\n",
        "    and r11, 255\n",
    ]
    reps = insts_per_fn // len(pattern)
    for fi in range(num_funcs):
        lines.append(f"pub fn hot_{fi}() abi(sysv64) unchecked(all) {{\n")
        lines.append("    push rbp\n")
        lines.append("    mov rbp, rsp\n")
        lines.append("    sub rsp, 32\n")
        lines.append("    mov [rbp - 8], rdi\n")
        lines.append("    mov rax, [rip + g_const_pool]\n")
        lines.append("    mov rcx, 100\n")
        lines.append("    mov r11, rsi\n")
        for r in range(reps):
            if r % 25 == 0:
                lines.append(f".L_{r}:\n")
            lines.extend(pattern)
            if r % 25 == 24:
                lines.append("    cmp rcx, 0\n")
                lines.append(f"    je .L_next_{r}\n")
                lines.append("    add rax, 1\n")
                lines.append(f".L_next_{r}:\n")
        lines.append("    add rsp, 32\n")
        lines.append("    pop rbp\n")
        lines.append("    ret\n")
        lines.append("}\n\n")

    out_path.write_text("".join(lines), encoding="utf-8")


def gen_arm64_mixed(out_path: Path, num_funcs: int = 200, blocks_per_fn: int = 20) -> None:
    """Large AArch64 benchmark covering structs, auto frames, loops, cbz/cbnz, stp/ldp, and verifiers."""
    lines: list[str] = [
        "// Synthetic AArch64 mixed benchmark (~60k LOC)\n",
        "pub struct ArmPair layout(explicit) {\n",
        "    a: u64 @ 0\n",
        "    b: u64 @ 8\n",
        "}\n",
        "static_assert sizeof(ArmPair) == 16\n\n",
    ]
    for fi in range(num_funcs):
        lines.append(
            f"pub fn arm_fn_{fi}(p: ptr<ArmPair> @ x0, n: u64 @ x1) -> u64 @ x0 abi(aapcs64) frame(auto) {{\n"
        )
        lines.append("    local acc: u64\n")
        lines.append("    reg s: u64 = x2\n")
        lines.append("    reg t: u64 = x3\n")
        lines.append("    reg u: u64 = x4\n")
        lines.append("    ldr s, [p.a]\n")
        lines.append("    ldr t, [p.b]\n")
        lines.append("    mov u, n\n")
        lines.append("    str s, [acc]\n")
        for bi in range(blocks_per_fn):
            lines.append(f".B{bi}:\n")
            lines.append("    add s, s, t\n")
            lines.append("    eor t, t, u\n")
            lines.append("    add s, s, #7\n")
            lines.append("    sub u, u, #1\n")
            lines.append("    orr t, t, u\n")
            lines.append("    mul s, s, t\n")
            lines.append("    add s, s, u\n")
            lines.append("    str s, [acc]\n")
            nxt = f".B{bi + 1}" if bi + 1 < blocks_per_fn else ".done"
            lines.append(f"    cbz u, {nxt}\n")
            lines.append("    ldr t, [acc]\n")
            lines.append("    add s, s, t\n")
        lines.append(".done:\n")
        lines.append("    mov x0, s\n")
        lines.append("    return\n")
        lines.append("}\n\n")

    out_path.write_text("".join(lines), encoding="utf-8")


def gen_nasm_corpus(out_path: Path, num_funcs: int = 300) -> None:
    """Large synthetic NASM x86-64 benchmark (~25k LOC) exercising macros, default rel, data, and atomics."""
    lines: list[str] = [
        "bits 64\n",
        "default rel\n\n",
        "%define STEP 8\n",
        "%macro MIX4 2\n",
        "%%top:\n",
        "    add %1, %2\n",
        "    xor %2, %1\n",
        "    add %1, STEP\n",
        "    dec rcx\n",
        "    jnz %%top\n",
        "%endmacro\n\n",
        "section .rodata\n",
        'banner db "asmwise-nasm-bench", 0\n',
        "seeds dq 0FFh, $100, 1010b, 77q\n\n",
        "section .bss\n",
        "scratch resb 256\n\n",
        "section .text\n",
    ]
    for fi in range(num_funcs):
        lines.append(f"global nasm_fn_{fi}\n")
        lines.append(f"nasm_fn_{fi}:\n")
        lines.append("    push rbp\n")
        lines.append("    mov rbp, rsp\n")
        lines.append("    mov rax, rdi\n")
        lines.append("    mov rdx, rsi\n")
        lines.append("    mov rcx, 4\n")
        lines.append("    MIX4 rax, rdx\n")
        for bi in range(12):
            lines.append(f".b{bi}:\n")
            lines.append("    add rax, rdx\n")
            lines.append("    xor rdx, r8\n")
            lines.append("    lea r9, [rel banner]\n")
            lines.append("    mov r10, qword [seeds + 8]\n")
            lines.append("    add rax, r10\n")
            lines.append("    cmp rax, 0\n")
            nxt = f".b{bi + 1}" if bi + 1 < 12 else ".done"
            lines.append(f"    je short {nxt}\n")
        lines.append(".done:\n")
        lines.append("    lock add dword [scratch], eax\n")
        lines.append("    pop rbp\n")
        lines.append("    ret\n\n")
    out_path.write_text("".join(lines), encoding="utf-8")


def gen_masm_corpus(out_path: Path, num_funcs: int = 300) -> None:
    """Large synthetic MASM/ML64 Windows x86-64 benchmark (~25k LOC) with SEH, @@/@F/@B, and DUP data."""
    lines: list[str] = [
        "SCALE EQU 16\n\n",
        "_RDATA SEGMENT READONLY 'CONST'\n",
        "ALIGN 16\n",
        "masm_iv:\n",
        "    dd 6A09E667H, 0BB67AE85H, 4 dup (4)\n",
        "_RDATA ENDS\n\n",
        ".DATA?\n",
        "masm_buf BYTE 128 DUP (?)\n\n",
        "_TEXT SEGMENT ALIGN(16) 'CODE'\n",
    ]
    for fi in range(num_funcs):
        lines.append(f"PUBLIC masm_fn_{fi}\n")
        lines.append(f"masm_fn_{fi} PROC FRAME\n")
        lines.append("    push rbp\n")
        lines.append("    .PUSHREG rbp\n")
        lines.append("    mov rbp, rsp\n")
        lines.append("    .SETFRAME rbp, 0\n")
        lines.append("    .ENDPROLOG\n")
        lines.append("    mov rax, rcx\n")
        lines.append("    mov r8, rdx\n")
        lines.append("    test rcx, rcx\n")
        lines.append("    jz SHORT @F\n")
        lines.append("@@:\n")
        for bi in range(10):
            lines.append(f"lbl_{bi}:\n")
            lines.append("    add rax, SCALE\n")
            lines.append("    xor rax, r8\n")
            lines.append("    mov r9d, DWORD PTR [masm_iv]\n")
            lines.append("    add eax, r9d\n")
            lines.append("    lea r10, masm_buf\n")
            lines.append("    add r8, 1\n")
        lines.append("    dec rcx\n")
        lines.append("    jnz @B\n")
        lines.append("@@:\n")
        lines.append("    pop rbp\n")
        lines.append("    ret\n")
        lines.append(f"masm_fn_{fi} ENDP\n\n")
    lines.append("_TEXT ENDS\nEND\n")
    out_path.write_text("".join(lines), encoding="utf-8")


def gen_darwin_arm64_corpus(out_path: Path, num_funcs: int = 300) -> None:
    """Large synthetic macOS Mach-O AArch64 benchmark (~25k LOC) with @PAGE/@PAGEOFF and apple_arm64."""
    lines: list[str] = [
        "    .section __DATA,__data\n",
        "_mac_tbl:\n",
        "    .quad 0x1122334455667788, 42, 99, 123\n\n",
        "    .section __TEXT,__text,regular,pure_instructions\n",
        "    .build_version macos, 14, 0\n",
    ]
    for fi in range(num_funcs):
        lines.append(f"    .globl _mac_fn_{fi}\n")
        lines.append(f"_mac_fn_{fi}:\n")
        lines.append("    stp x29, x30, [sp, #-16]!\n")
        lines.append("    mov x29, sp\n")
        lines.append("    adrp x2, _mac_tbl@PAGE\n")
        lines.append("    add x2, x2, _mac_tbl@PAGEOFF\n")
        lines.append("    ldr x3, [x2]\n")
        for bi in range(12):
            lines.append(f"LBB{fi}_{bi}:\n")
            lines.append("    add x0, x0, x1\n")
            lines.append("    eor x1, x1, x3\n")
            lines.append("    add x0, x0, #7\n")
            lines.append("    subs x1, x1, #1\n")
            nxt = f"LBB{fi}_{bi + 1}" if bi + 1 < 12 else f"LBB{fi}_done"
            lines.append(f"    cbz x1, {nxt}\n")
        lines.append(f"LBB{fi}_done:\n")
        lines.append("    ldp x29, x30, [sp], #16\n")
        lines.append("    ret\n\n")
    lines.append("    .subsections_via_symbols\n")
    out_path.write_text("".join(lines), encoding="utf-8")


def gen_armasm64_corpus(out_path: Path, num_funcs: int = 300) -> None:
    """Large synthetic Windows MSVC armasm64 benchmark (~25k LOC) with AREA, PROC, %F/%B, and MACRO."""
    lines: list[str] = [
        "STEP EQU &10\n\n",
        "    AREA |.rdata|, DATA, READONLY\n",
        "|win_arm_tbl|\n",
        "    DCD &11223344, 2_1010, 42, 99\n\n",
        "    AREA |.bss|, DATA, NOINIT\n",
        "win_arm_buf SPACE 64\n\n",
        "    AREA |.text|, CODE, READONLY\n",
        "    MACRO\n",
        "$lbl STEP_ADD $r\n",
        "$lbl\n",
        "    add $r, $r, #STEP\n",
        "    MEND\n\n",
    ]
    for fi in range(num_funcs):
        lines.append(f"    EXPORT |wa_fn_{fi}|\n")
        lines.append(f"|wa_fn_{fi}| PROC\n")
        lines.append("    stp fp, lr, [sp, #-16]!\n")
        lines.append("    mov fp, sp\n")
        lines.append("    PROLOG_END\n")
        lines.append("    adrp x2, |win_arm_tbl|\n")
        lines.append("    add x2, x2, :lo12:|win_arm_tbl|\n")
        lines.append("    ldr w3, [x2]\n")
        lines.append("    cbz x0, %F1\n")
        lines.append("0\n")
        for bi in range(10):
            lines.append(f"blk_{bi} STEP_ADD x1\n")
            lines.append("    eor x1, x1, x3\n")
            lines.append("    add x1, x1, x0\n")
            lines.append("    orr x1, x1, #1\n")
        lines.append("    subs x0, x0, #1\n")
        lines.append("    b.ne %B0\n")
        lines.append("1\n")
        lines.append("    mov x0, x1\n")
        lines.append("    ldp fp, lr, [sp], #16\n")
        lines.append("    ret\n")
        lines.append("    ENDP\n\n")
    lines.append("    END\n")
    out_path.write_text("".join(lines), encoding="utf-8")


def build_multisyntax_corpus(
    corpus_dir: Path, asm2aw: Path
) -> tuple[list[tuple[str, Path, str, list[str]]], list[tuple[str, list[str], Path, list[str]]]]:
    """Generate and translate large NASM, MASM, Darwin Mach-O, and armasm64 corpora."""
    ms_dir = corpus_dir / "multisyntax"
    ms_dir.mkdir(parents=True, exist_ok=True)

    specs = [
        ("nasm_x86_64", ms_dir / "nasm_x86_64.nasm", gen_nasm_corpus, "x86_64-linux-elf"),
        ("masm_win64", ms_dir / "masm_win64.asm", gen_masm_corpus, "x86_64-windows"),
        ("darwin_arm64", ms_dir / "darwin_arm64.s", gen_darwin_arm64_corpus, "aarch64-macos"),
        ("armasm64_win", ms_dir / "armasm64_win.asm", gen_armasm64_corpus, "aarch64-windows"),
    ]
    workloads: list[tuple[str, Path, str, list[str]]] = []
    asm2aw_jobs: list[tuple[str, list[str], Path, list[str]]] = []

    for tag, src_path, gen_fn, target in specs:
        gen_fn(src_path)
        aw_out = ms_dir / f"{tag}.aw"
        r = subprocess.run(
            [str(asm2aw), "--dialect", "auto", "--no-comments", "-o", str(aw_out), str(src_path)],
            capture_output=True,
            text=True,
        )
        if r.returncode == 0 and aw_out.exists():
            workloads.append((tag, aw_out, target, []))
            asm2aw_jobs.append((tag, ["--dialect", "auto", "--no-comments"], aw_out, [str(src_path)]))
        else:
            sys.stderr.write(f"warning: asm2aw failed for {tag}: {r.stderr.strip()}\n")

    return workloads, asm2aw_jobs


def build_compiler_corpus(
    corpus_dir: Path, asm2aw: Path, cxx: str
) -> tuple[list[tuple[str, Path, str, list[str]]], list[tuple[str, list[str], Path, list[str]]]]:
    """Compile asmwise's own C++ sources to .s (Intel & AT&T) and translate via asm2aw."""
    workloads: list[tuple[str, Path, str, list[str]]] = []
    asm2aw_jobs: list[tuple[str, list[str], Path, list[str]]] = []
    if not shutil.which(cxx):
        return workloads, asm2aw_jobs
    if platform.machine().lower() not in ("x86_64", "amd64"):
        return workloads, asm2aw_jobs

    comp_dir = corpus_dir / "compiler"
    comp_dir.mkdir(parents=True, exist_ok=True)
    cpp_sources = [
        "src/frontend/parser.cpp",
        "src/sema/resolver.cpp",
        "src/arch/x86_64/encode.cpp",
        "src/arch/aarch64/encode.cpp",
    ]
    cflags = ["-std=c++23", "-fno-exceptions", "-fno-rtti", "-Isrc", "-Ibuild/gen", "-I.", "-O2", "-S"]

    for dialect_tag, extra_flags, asm2aw_dialect in [
        ("compiler_x86_intel", ["-masm=intel"], "gas-intel"),
        ("compiler_x86_att", [], "gas-att"),
    ]:
        s_files: list[str] = []
        for src in cpp_sources:
            src_p = Path(src)
            if not src_p.exists():
                continue
            tag_name = f"{src_p.parent.name}_{src_p.stem}"
            s_out = comp_dir / f"{tag_name}_{dialect_tag}.s"
            needs_rebuild = (not s_out.exists()) or (src_p.stat().st_mtime > s_out.stat().st_mtime)
            if needs_rebuild:
                cmd = [cxx, *cflags, *extra_flags, src, "-o", str(s_out)]
                r = subprocess.run(cmd, capture_output=True, text=True)
                if r.returncode != 0:
                    sys.stderr.write(f"warning: compiler corpus build failed for {src} ({dialect_tag}): {r.stderr.splitlines()[:1]}\n")
                    continue
            s_files.append(str(s_out))
        if not s_files:
            continue
        aw_out = comp_dir / f"{dialect_tag}.aw"
        r = subprocess.run(
            [str(asm2aw), "--dialect", asm2aw_dialect, "--no-comments", "-o", str(aw_out), *s_files],
            capture_output=True,
            text=True,
        )
        if r.returncode == 0 and aw_out.exists():
            workloads.append((dialect_tag, aw_out, "x86_64-linux-elf", []))
            asm2aw_jobs.append((dialect_tag, ["--dialect", asm2aw_dialect, "--no-comments"], aw_out, s_files))
        else:
            sys.stderr.write(f"warning: asm2aw failed for {dialect_tag}: {r.stderr.strip()}\n")

    return workloads, asm2aw_jobs


def build_human_corpus(
    human_dir: Path, corpus_dir: Path, asm2aw: Path
) -> tuple[list[tuple[str, Path, str, list[str]]], list[tuple[str, list[str], Path, list[str]]]]:
    """Translate any external human-written .s/.S/.asm/.nasm files found under human_dir."""
    workloads: list[tuple[str, Path, str, list[str]]] = []
    asm2aw_jobs: list[tuple[str, list[str], Path, list[str]]] = []
    if not human_dir.exists():
        return workloads, asm2aw_jobs

    out_dir = corpus_dir / "human_aw"
    out_dir.mkdir(parents=True, exist_ok=True)

    x86_files = sorted(
        set(
            glob.glob(str(human_dir / "**" / "*x86_64*" / "*.[sS]"), recursive=True)
            + glob.glob(str(human_dir / "**" / "*x86-64*.[sS]"), recursive=True)
            + glob.glob(str(human_dir / "**" / "*x86_64*elf_gas.S"), recursive=True)
        )
    )
    arm_files = sorted(
        set(
            p
            for p in (
                glob.glob(str(human_dir / "**" / "*aarch64*" / "*.[sS]"), recursive=True)
                + glob.glob(str(human_dir / "**" / "*arm64*elf_gas.S"), recursive=True)
            )
            if "macho_gas" not in p
        )
    )
    darwin_arm_files = sorted(
        set(glob.glob(str(human_dir / "**" / "*arm64*macho_gas.S"), recursive=True))
    )
    masm_files = sorted(
        set(
            glob.glob(str(human_dir / "**" / "*windows_msvc.asm"), recursive=True)
            + glob.glob(str(human_dir / "**" / "*x86_64*_masm.asm"), recursive=True)
        )
    )
    armasm_files = sorted(
        set(glob.glob(str(human_dir / "**" / "*arm64*_armasm.asm"), recursive=True))
    )
    nasm_files = sorted(
        set(
            glob.glob(str(human_dir / "**" / "*.nasm"), recursive=True)
            + glob.glob(str(human_dir / "**" / "*.yasm"), recursive=True)
            + glob.glob(str(human_dir / "**" / "simd" / "x86_64" / "*.asm"), recursive=True)
            + [
                p
                for p in glob.glob(str(human_dir / "isa-l" / "**" / "*.asm"), recursive=True)
                if "/include/" not in p.replace("\\", "/")
            ]
        )
    )

    for tag, dialect_arg, target, files in [
        ("human_x86_64", "auto", "x86_64-linux-elf", x86_files),
        ("human_aarch64", "gas-aarch64", "aarch64-linux-elf", arm_files),
        ("human_darwin_arm64", "gas-aarch64", "aarch64-macos", darwin_arm_files),
        ("human_masm_win64", "masm", "x86_64-windows", masm_files),
        ("human_armasm64", "armasm64", "aarch64-windows", armasm_files),
        ("human_nasm_x64", "nasm", "x86_64-linux-elf", nasm_files),
    ]:
        if not files:
            continue
        aw_out = out_dir / f"{tag}.aw"
        r = subprocess.run(
            [str(asm2aw), "--dialect", dialect_arg, "--no-comments", "-o", str(aw_out), *files],
            capture_output=True,
            text=True,
        )
        if r.returncode == 0 and aw_out.exists():
            workloads.append((tag, aw_out, target, []))
            asm2aw_jobs.append((tag, ["--dialect", dialect_arg, "--no-comments"], aw_out, files))
        else:
            sys.stderr.write(f"warning: asm2aw failed for {tag}: {r.stderr.strip()}\n")

    return workloads, asm2aw_jobs


def detect_time_mode() -> str:
    """Detect GNU /usr/bin/time -v, BSD /usr/bin/time -l, or none."""
    if not Path("/usr/bin/time").exists():
        return "none"
    r = subprocess.run(["/usr/bin/time", "-v", "true"], stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
    if r.returncode == 0 and "Maximum resident set size" in r.stderr:
        return "gnu"
    r = subprocess.run(["/usr/bin/time", "-l", "true"], stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
    if r.returncode == 0 and "maximum resident set size" in r.stderr.lower():
        return "bsd"
    return "none"


_TIME_MODE: str | None = None


def run_timed(cmd: list[str], runs: int) -> tuple[float, float, int]:
    """Run command `runs` times; return (median_ms, min_ms, max_rss_kb)."""
    global _TIME_MODE
    if _TIME_MODE is None:
        _TIME_MODE = detect_time_mode()

    times_ms: list[float] = []
    max_rss_kb = 0

    for _ in range(runs):
        t0 = time.perf_counter()
        if _TIME_MODE == "gnu":
            r = subprocess.run(
                ["/usr/bin/time", "-v", *cmd],
                stdout=subprocess.DEVNULL,
                stderr=subprocess.PIPE,
                text=True,
            )
            dt = (time.perf_counter() - t0) * 1000.0
            if r.returncode != 0:
                sys.stderr.write(f"Command failed ({r.returncode}): {' '.join(cmd)}\n{r.stderr}\n")
                sys.exit(1)
            m = re.search(r"Maximum resident set size \(kbytes\):\s*(\d+)", r.stderr)
            if m:
                max_rss_kb = max(max_rss_kb, int(m.group(1)))
        elif _TIME_MODE == "bsd":
            r = subprocess.run(
                ["/usr/bin/time", "-l", *cmd],
                stdout=subprocess.DEVNULL,
                stderr=subprocess.PIPE,
                text=True,
            )
            dt = (time.perf_counter() - t0) * 1000.0
            if r.returncode != 0:
                sys.stderr.write(f"Command failed ({r.returncode}): {' '.join(cmd)}\n{r.stderr}\n")
                sys.exit(1)
            m = re.search(r"(\d+)\s+maximum resident set size", r.stderr, re.IGNORECASE)
            if m:
                # macOS reports bytes; convert to KiB
                raw_rss = int(m.group(1))
                rss_kb = raw_rss // 1024 if sys.platform == "darwin" else raw_rss
                max_rss_kb = max(max_rss_kb, rss_kb)
        else:
            r = subprocess.run(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
            dt = (time.perf_counter() - t0) * 1000.0
            if r.returncode != 0:
                sys.stderr.write(f"Command failed ({r.returncode}): {' '.join(cmd)}\n{r.stderr}\n")
                sys.exit(1)
        times_ms.append(dt)

    return statistics.median(times_ms), min(times_ms), max_rss_kb


def main() -> int:
    ap = argparse.ArgumentParser(description="Benchmark asmwise across synthetic, compiler, and human corpora.")
    ap.add_argument("--bin", default="build/asmwise", help="Path to asmwise binary")
    ap.add_argument("--asm2aw", default="build/asm2aw", help="Path to asm2aw binary")
    ap.add_argument("--corpus-dir", default="build/bench-corpus", help="Working dir for generated/translated corpora")
    ap.add_argument("--human-dir", default="build/bench-corpus/human", help="Optional dir of real-world .s/.S repos")
    ap.add_argument("--cxx", default="clang++", help="C++ compiler used for compiler-generated .s workload")
    ap.add_argument("--runs", type=int, default=3, help="Number of timed runs per workload (median reported)")
    ap.add_argument("--save", default="", help="Save JSON benchmark results (with .o SHA-256 hashes) to path")
    ap.add_argument("--compare", default="", help="Compare against saved baseline JSON and verify .o SHA-256 equality")
    ap.add_argument("--skip-compiler", action="store_true", help="Skip clang++ -S compiler-generated workload")
    args = ap.parse_args()

    if args.runs < 1:
        sys.stderr.write("error: --runs must be >= 1\n")
        return 1

    asmwise = Path(args.bin)
    asm2aw = Path(args.asm2aw)
    if not asmwise.exists():
        sys.stderr.write(f"error: asmwise binary not found at {asmwise}\n")
        return 1

    corpus_dir = Path(args.corpus_dir)
    synth_dir = corpus_dir / "synth"
    obj_dir = corpus_dir / "obj"
    synth_dir.mkdir(parents=True, exist_ok=True)
    obj_dir.mkdir(parents=True, exist_ok=True)

    # Generate deterministic synthetic workloads
    p_cfg = synth_dir / "x86_large_cfg.aw"
    p_fns = synth_dir / "x86_many_fns.aw"
    p_hot = synth_dir / "x86_hot_loop.aw"
    p_arm = synth_dir / "arm64_mixed.aw"

    gen_x86_large_cfg(p_cfg)
    gen_x86_many_fns(p_fns)
    gen_x86_hot_loop(p_hot)
    gen_arm64_mixed(p_arm)

    workloads: list[tuple[str, Path, str, list[str]]] = [
        ("x86_large_cfg", p_cfg, "x86_64-linux-elf", []),
        ("x86_large_cfg_O1", p_cfg, "x86_64-linux-elf", ["-O1"]),
        ("x86_many_fns", p_fns, "x86_64-linux-elf", []),
        ("x86_hot_loop", p_hot, "x86_64-linux-elf", []),
        ("arm64_mixed", p_arm, "aarch64-linux-elf", []),
    ]

    asm2aw_jobs: list[tuple[str, list[str], Path, list[str]]] = []

    if asm2aw.exists():
        ms_wl, ms_jobs = build_multisyntax_corpus(corpus_dir, asm2aw)
        workloads.extend(ms_wl)
        asm2aw_jobs.extend(ms_jobs)

    if not args.skip_compiler and asm2aw.exists():
        c_wl, c_jobs = build_compiler_corpus(corpus_dir, asm2aw, args.cxx)
        workloads.extend(c_wl)
        asm2aw_jobs.extend(c_jobs)

    if asm2aw.exists():
        h_wl, h_jobs = build_human_corpus(Path(args.human_dir), corpus_dir, asm2aw)
        workloads.extend(h_wl)
        asm2aw_jobs.extend(h_jobs)

    baseline: dict[str, dict] = {}
    if args.compare:
        cmp_p = Path(args.compare)
        if not cmp_p.exists():
            sys.stderr.write(f"error: baseline file not found: {cmp_p}\n")
            return 1
        baseline = json.loads(cmp_p.read_text(encoding="utf-8"))

    results: dict[str, dict] = {}
    print(f"{'Workload':<20} {'LOC':>8} {'Med ms':>9} {'Min ms':>9} {'KLOC/s':>9} {'RSS MB':>8} {'Obj KB':>8}  {'Delta'}")
    print("-" * 92)

    total_ms = 0.0
    matched_cur_ms = 0.0
    total_base_ms = 0.0
    sha_mismatch = False

    for name, aw_path, target, extra_flags in workloads:
        loc = count_lines(aw_path)
        obj_path = obj_dir / f"{name}.o"
        cmd = [str(asmwise), "--target", target, *extra_flags, "-o", str(obj_path), str(aw_path)]
        med_ms, min_ms, rss_kb = run_timed(cmd, args.runs)
        kloc_s = (loc / 1000.0) / (med_ms / 1000.0) if med_ms > 0 else 0.0
        rss_mb = rss_kb / 1024.0
        obj_kb = obj_path.stat().st_size / 1024.0
        digest = sha256_file(obj_path)

        results[name] = {
            "loc": loc,
            "med_ms": round(med_ms, 2),
            "min_ms": round(min_ms, 2),
            "kloc_s": round(kloc_s, 1),
            "rss_kb": rss_kb,
            "obj_bytes": obj_path.stat().st_size,
            "sha256": digest,
        }
        total_ms += med_ms

        delta_str = ""
        if name in baseline:
            b = baseline[name]
            b_ms = b["med_ms"]
            total_base_ms += b_ms
            matched_cur_ms += med_ms
            speedup = b_ms / med_ms if med_ms > 0 else 0.0
            b_rss = b.get("rss_kb", 0)
            rss_delta = f" RSS {rss_kb/b_rss:.2f}x" if b_rss > 0 and rss_kb > 0 else ""
            eq = "OK" if b.get("sha256") == digest else "SHA-DIFF!"
            if eq != "OK":
                sha_mismatch = True
            delta_str = f"{speedup:5.2f}x{rss_delta} [{eq}]"

        print(
            f"{name:<20} {loc:>8} {med_ms:>9.1f} {min_ms:>9.1f} {kloc_s:>9.1f} {rss_mb:>8.1f} {obj_kb:>8.1f}  {delta_str}"
        )

    print("-" * 92)
    if total_base_ms > 0 and matched_cur_ms > 0:
        print(
            f"TOTAL: {total_ms:.1f} ms (matched {matched_cur_ms:.1f} ms vs baseline {total_base_ms:.1f} ms -> "
            f"{total_base_ms / matched_cur_ms:.2f}x overall speedup)"
        )
    else:
        print(f"TOTAL: {total_ms:.1f} ms")

    if asm2aw_jobs:
        print("\nasm2aw Translation Benchmarks:")
        print(f"{'Corpus':<20} {'In LOC':>8} {'Med ms':>9} {'Min ms':>9} {'KLOC/s':>9} {'RSS MB':>8}")
        print("-" * 70)
        tot_a2a = 0.0
        for tag, flags, aw_out, src_files in asm2aw_jobs:
            in_loc = sum(count_lines(Path(p)) for p in src_files)
            cmd = [str(asm2aw), *flags, "-o", str(aw_out), *src_files]
            med_ms, min_ms, rss_kb = run_timed(cmd, args.runs)
            kloc_s = (in_loc / 1000.0) / (med_ms / 1000.0) if med_ms > 0 else 0.0
            rss_mb = rss_kb / 1024.0
            tot_a2a += med_ms
            results[f"asm2aw:{tag}"] = {
                "in_loc": in_loc,
                "med_ms": round(med_ms, 2),
                "min_ms": round(min_ms, 2),
                "kloc_s": round(kloc_s, 1),
                "rss_kb": rss_kb,
            }
            print(f"{tag:<20} {in_loc:>8} {med_ms:>9.1f} {min_ms:>9.1f} {kloc_s:>9.1f} {rss_mb:>8.1f}")
        print("-" * 70)
        print(f"TOTAL asm2aw: {tot_a2a:.1f} ms")

    if args.save:
        Path(args.save).parent.mkdir(parents=True, exist_ok=True)
        Path(args.save).write_text(json.dumps(results, indent=2), encoding="utf-8")
        print(f"Saved baseline to {args.save}")

    if sha_mismatch:
        sys.stderr.write("ERROR: Object file SHA-256 mismatch detected against baseline!\n")
        return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
