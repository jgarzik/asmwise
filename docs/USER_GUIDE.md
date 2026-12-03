# `asmwise` User Guide & Language Reference

Practical guide to the **`asmwise`** assembler and the `.aw` assembly language targeting **x86-64** and **aarch64** across **Linux (ELF64)**, **macOS (Mach-O64)**, and **Windows (PE/COFF64)**. For the formal definition, PEG grammar, and verifier rules, see [`spec/SPEC.md`](../spec/SPEC.md), [`spec/grammar.peg`](../spec/grammar.peg), and [`spec/lexical.toml`](../spec/lexical.toml). For what the static checks do **not** catch, see [`docs/LIMITATIONS.md`](LIMITATIONS.md).

> `asmwise` is an early, experimental project. The static checks catch many common mistakes, but passing them does not prove a program correct.

---

## Table of Contents

1. [Overview & Design Philosophy](#1-overview--design-philosophy)
2. [CLI Reference & Target Triples](#2-cli-reference--target-triples)
3. [Lexical Structure](#3-lexical-structure)
4. [Modules & Semantic Imports](#4-modules--semantic-imports)
5. [Type System, Structs, Unions, Enums & Bitstructs](#5-type-system-structs-unions-enums--bitstructs)
6. [Compile-Time Constants, `static_assert` & Static Data](#6-compile-time-constants-static_assert--static-data)
7. [Named Registers, Lexical Scopes & No-Spill Allocation](#7-named-registers-lexical-scopes--no-spill-allocation)
8. [Functions, ABIs & Automatic Stack Frames](#8-functions-abis--automatic-stack-frames)
9. [Machine Instructions, Typed Memory, Pseudo-Ops & Sugar](#9-machine-instructions-typed-memory-pseudo-ops--sugar)
10. [Structured Control Flow & Typed Calls](#10-structured-control-flow--typed-calls)
11. [Custom Execution Contexts & Handlers](#11-custom-execution-contexts--handlers)
12. [Hygienic Typed Macros & `comptime` Metaprogramming](#12-hygienic-typed-macros--comptime-metaprogramming)
13. [Static Verification Suite & Escape Hatches](#13-static-verification-suite--escape-hatches)
14. [Advisory Lints & Opt-In Optimizer (`-O1`)](#14-advisory-lints--opt-in-optimizer--o1)
15. [Debug Info, Unwind Tables & C Interoperability](#15-debug-info-unwind-tables--c-interoperability)
16. [Complete Diagnostics Catalog](#16-complete-diagnostics-catalog)

---

## 1. Overview & Design Philosophy

You choose every register, memory access, flag use and instruction, as in a traditional assembler. `asmwise` adds types and contracts on top and checks them on every control-flow path through each function. The checks and their known gaps are described in [Section 13](#13-static-verification-suite--escape-hatches) and [`LIMITATIONS.md`](LIMITATIONS.md).

- **No runtime cost:** Types, register aliases, flag handles, ownership obligations, and lock contracts exist only at assembly time and emit no instructions.
- **Predictable machine code:** Default mode emits your exact chosen instructions with no silent rewrites and no hidden register spills. Safe optimizations are strictly opt-in (`-O1` or `optimize` blocks).
- **Unified modern syntax:** Destination-first **Intel syntax** on x86-64 and destination-first **ARM UAL syntax** on aarch64, wrapped in brace-delimited declarations and structured blocks.
- **Cross-platform native objects:** Table-driven x86-64 and aarch64 instruction encoders feed LLVM MC to emit linker-ready ELF64, Mach-O64, and PE/COFF64 objects with default-on DWARF v5, Win64/WinARM64 SEH, and Mach-O compact unwind.

---

## 2. CLI Reference & Target Triples

```text
Usage: asmwise [options] <input.aw | input.s | -> [input2.s ...]
```

| Flag | Description |
| --- | --- |
| `--target <triple>` | Target architecture, OS, and object format (defaults to host platform; supports `--target=<triple>`) |
| `-arch <arch>` | macOS `as`-style architecture override: `x86_64`, `arm64`, or `aarch64` (32-bit architectures are rejected) |
| `--64` | Assemble 64-bit code (GNU `as` compatibility; `--32` / `--x32` are rejected with a clear error) |
| `-o`, `--output <file>` | Output object file path (defaults to `<input>.o`, or `a.out` for stdin `-`, multi-file inputs, or when invoked via a symlink named `as`; supports `-o<file>` and `--output=<file>`) |
| `-I`, `--include <dir>` | Add a module import and preprocessor include search directory (repeatable; supports `-I<dir>`, `--include=<dir>`) |
| `-x`, `--dialect <d>` | Force translation of non-`.aw` assembly via `asm2aw` (`auto`, `gas-att`, `gas-intel`, `gas-aarch64`, `nasm`, `masm`, `armasm64`); auto-enabled for `.s`, `.S`, `.asm`, `.nasm`, `.yasm` inputs |
| `-msyntax=att\|intel` | GAS syntax hint (`att` or `intel`) for translated inputs |
| `--defsym SYM=VAL` | Define a preprocessor symbol/constant (GNU `as` compatibility; supports `--defsym=SYM=VAL`) |
| `-DNAME[=VAL]`, `-UNAME` | Define or undefine preprocessor macros for translated inputs (bare `-D` is accepted as a GNU `as` no-op) |
| `-O1`, `--optimize` | Enable opt-in safe optimizer passes across the translation unit (`-O0` disables) |
| `-g`, `--gdwarf-2..5` | Emit DWARF v5, SEH, and compact unwind info (enabled by default; accepts `--gen-debug`, `-g1`..`-g3`) |
| `-g0`, `--no-debug` | Disable DWARF v5, SEH, and compact unwind emission |
| `-W`, `--no-warn` | Suppress assembler warnings (`--warn` re-enables) |
| `--fatal-warnings` | Treat any assembler warning as a fatal error (exit code 1) |
| `--check` | Parse, resolve, lower, and run all static verifiers without writing an object |
| `--check-syntax` | Run lexer and parser syntax check only (no semantic resolution or imports) |
| `--emit-asm` | Print lowered textual assembly listing to stdout |
| `--dump-ast` | Print parsed flat Arena AST to stdout |
| `--dump-hir` | Print resolved Typed HIR summary to stdout |
| `--dump-mir` | Print MIR instruction listing to stdout |
| `--dump-cfg` | Print per-function CFG basic-block graph to stdout |
| `--encode-hex <inst>` | Encode a single instruction for `--target` and print lowercase hex bytes |
| `-v`, `-V`, `--version` | Print version information (`-v`/`-V` continue assembling if inputs are provided, matching GNU `as`) |
| `-h`, `--help` | Display help message |

### Drop-In OS `as` Compatibility & `asm2aw`

`asmwise` accepts standard benign GNU/macOS `as` compatibility flags (`--noexecstack`, `--execstack`, `-march=*`, `-mcpu=*`, `-mtune=*`, `-L`, `-f`, `-R`, `-K`, `-Qy`/`-Qn`, `-n`, `-Z`, `--keep-locals`, `--compress-debug-sections*`, `-MD <file>`, `-macos_version_min`, listing `-a*`), reads stdin via `-` (or piped stdin), and transparently translates `.s`/`.S`/`.asm`/`.nasm`/`.yasm` files via `asm2aw` so `AS=asmwise` works as a drop-in 64-bit assembler.

```bash
# Assemble compiler output directly from stdin
clang -O2 -S -o - foo.c | ./build/asmwise --64 --noexecstack -o foo.o -

# Standalone translation to inspect/edit generated .aw source
./build/asm2aw input.asm -o input.aw --stats
```

See [`docs/ASM2AW.md`](ASM2AW.md) for the complete `asm2aw` CLI reference, supported dialects (GAS AT&T/Intel/AArch64 across Linux/macOS/Windows, NASM/YASM, MASM/ML64, MSVC `armasm64`), preprocessor features, and benchmarks.

### Supported Target Triples

| Triple | Aliases | Arch | Object Format | Default ABI | Unwind & Debug |
| --- | --- | --- | --- | --- | --- |
| `x86_64-linux-elf` | `x86_64-linux` | x86-64 | ELF64 | `sysv64` | DWARF v5 + `.eh_frame` |
| `aarch64-linux-elf` | `aarch64-linux` | AArch64 | ELF64 | `aapcs64` | DWARF v5 + `.eh_frame` |
| `x86_64-macos-macho` | `x86_64-macos` | x86-64 | Mach-O64 | `sysv64` | DWARF v5 + `__compact_unwind` |
| `aarch64-macos-macho` | `aarch64-macos`, `arm64-macos` | AArch64 | Mach-O64 | `apple_arm64` | DWARF v5 + `__compact_unwind` |
| `x86_64-windows-coff` | `x86_64-windows` | x86-64 | PE/COFF64 | `win64` | Win64 SEH (`.pdata`/`.xdata`) + DWARF v5 |
| `aarch64-windows-coff` | `aarch64-windows` | AArch64 | PE/COFF64 | `win_arm64` | WinARM64 SEH (`.pdata`/`.xdata`) + DWARF v5 |

---

## 3. Lexical Structure

### Comments
Three comment forms are supported:
- Assembly line comment: `; comment to end of line`
- C++ line comment: `// comment to end of line`
- Block comment: `/* multi-line comment */`

### Newlines & Statement Termination
Newlines terminate statements inside blocks and at top level. Newlines inside `(...)` and `[...]` are ignored so multi-line parameter lists, call arguments, and expressions format naturally.

### Identifiers & Labels
- Identifiers: `[A-Za-z_][A-Za-z0-9_]*`
- Function-local labels: `.name:` (defined) and `.name` (referenced). Whitespace before `.` distinguishes local labels (`jnz .loop`) from attached member/subregister/mnemonic dots (`obj.field`, `count.u32`, `b.eq`, `zero.noflags`, `atomic.add`).

### Literals
- Decimal: `42`, `1_000_000`
- Hexadecimal: `0xDEAD_BEEF`
- Binary: `0b1010_0101`
- Octal: `0o755`
- Character: `'A'`, `'\n'`, `'\0'`
- String: `"hello\n"`
- Float: `3.14`, `1.5e-3`
- Booleans & Null: `true`, `false`, `null`

### Operators
- Arithmetic: `+`, `-`, `*`, `/`, `%`
- Bitwise: `&`, `|`, `^`, `~`, `<<`, `>>`
- Equality: `==`, `!=`
- Signed comparisons: `<s`, `<=s`, `>s`, `>=s` (plain `<`, `<=`, `>`, `>=` default to signed)
- Unsigned comparisons: `<u`, `<=u`, `>u`, `>=u`
- Logical: `&&`, `||`, `!`
- Assignment sugar: `=`, `+=`, `-=`, `&=`, `|=`, `^=`
- Arrows & attributes: `->` (return type / flag binding / call result binding), `=>` (`match` arm), `@` (register binding / explicit offset), `..` (default initializer)

---

## 4. Modules & Semantic Imports

`asmwise` uses **semantic module imports** instead of a textual preprocessor:

```asm
import "vm_defs.aw"
```

- Paths are resolved relative to the importing file's directory first, then each `-I <dir>` search path.
- Each module is parsed **once** and deduplicated by canonical path.
- Cyclic imports are rejected with `E0101`. Missing files emit `E0100`.
- Imported modules export only items marked `pub` (plus `extern fn` signatures). Private helpers stay encapsulated.
- Translation unit model: one root `.aw` file assembles to one `.o`/`.obj` file.

---

## 5. Type System, Structs, Unions, Enums & Bitstructs

### Built-in Types

| Category | Types | Size (bytes) |
| --- | --- | --- |
| Void / Bool | `void`, `bool` | 0, 1 |
| Unsigned ints | `u8`, `u16`, `u32`, `u64`, `usize` | 1, 2, 4, 8, 8 |
| Signed ints | `i8`, `i16`, `i32`, `i64`, `isize` | 1, 2, 4, 8, 8 |
| Floating point | `f32`, `f64` | 4, 8 |
| Pointers & Ownership | `ptr<T>`, `owned<T>`, `consume<T>` | 8 |
| Concurrency | `atomic<T>` | `sizeof(T)` |
| Arrays | `[T : N]` or `T[N]` (fixed), `T[]` (flexible) | `sizeof(T) * N` / `0` |
| Code pointers | `fn(T1, T2) -> R abi(...)`, `handler<Ctx>` | 8 |

### Structs & Unions

Three layout modes are supported:
- `layout(c)` *(default)*: standard C natural alignment and tail padding.
- `layout(packed)`: 1-byte alignment, no padding.
- `layout(explicit)`: every field must declare `@ <byte_offset>`. Any field overlap is rejected with `E0202`.

Optional `align(N)` overrides minimum struct alignment. Fields may also be wrapped in `guarded(lock_field) { ... }` to enforce compile-time lock verification:

```asm
pub struct PyObject layout(explicit) align(8) {
    ob_ref_local:  u32               @ 0
    ob_ref_shared: atomic<u32>       @ 4
    ob_mutex:      u32               @ 8
    guarded(ob_mutex) {
        ob_type:   ptr<u64>          @ 16
    }
}

pub union Word {
    as_u64: u64
    as_f64: f64
}
```

### Enums

```asm
pub enum OpCode: u8 {
    OP_HALT = 0,
    OP_ADD  = 1,
    OP_SUB,         // auto-increments to 2
}
```

Enum variants are available as both `OpCode.OP_ADD` and unqualified `OP_ADD` in compile-time expressions, immediates, dispatch tables, and `match` arms.

### Bitstructs

```asm
pub bitstruct TaggedVal: u64 {
    payload: bits<60> @ 0
    tag:     bits<4>  @ 60
}
```

The assembler validates that bitfields stay within the backing integer width and do not overlap (`E0206`), and automatically synthesizes compile-time constants:
- `TaggedVal.payload.mask` (`0x0FFF_FFFF_FFFF_FFFF`)
- `TaggedVal.payload.shift` (`0`)
- `TaggedVal.payload.width` (`60`)
- `TaggedVal.tag.mask`, `TaggedVal.tag.shift` (`60`), `TaggedVal.tag.width` (`4`)

---

## 6. Compile-Time Constants, `static_assert` & Static Data

### Constants & Assertions

```asm
pub const PAGE_SIZE: u64 = 1 << 12
static_assert sizeof(PyObject) == 24, "PyObject header must be 24 bytes"
static_assert offsetof(PyObject, ob_type) == 16
static_assert alignof(PyObject) == 8
```

### Typed Static Data & Dispatch Tables

`static` defaults to read-only (`.rodata`); `static mut` places data in `.data`. An optional `section("...")` overrides the section name.

```asm
pub static zero_obj: PyObject = {
    ob_ref_local: 1,
    ob_type:      &zero_obj,   // emits 64-bit linker relocation
    ..zero                     // zero-fills all unspecified fields
}

pub static dispatch: [ptr<void> : 256] = {
    OP_HALT: &op_halt,
    OP_ADD:  &op_add,
    ..&op_invalid              // fills all remaining entries with &op_invalid
}
```

Missing struct fields without `..zero`, unknown field names, duplicate fields/indices, or out-of-bounds indices fail with `E0205`.

---

## 7. Named Registers, Lexical Scopes & No-Spill Allocation

### Explicit Physical Bindings & Subregister Projections

```asm
reg obj: ptr<PyObject> = rbx
reg count: u64 = rax

mov count.u32, 10        // lowers to `mov eax, 10`
mov count.u8, 20         // lowers to `mov al, 20`
```

Supported subregister suffixes: `.u64`/`.i64`, `.u32`/`.i32`, `.u16`/`.i16`, `.u8`/`.i8` (x86-64); `.u64`/`.i64` (`xN`) and `.u32`/`.i32` (`wN`) on aarch64. Invalid projections produce `E0302`.

Overlapping physical register bindings in the same scope (e.g., `reg a = rbx` and `reg b = ebx`) are rejected with `E0301`. Use lexical `scope { ... }` blocks to reuse physical registers cleanly:

```asm
scope {
    reg counter = rcx
    mov counter, 10
}
scope {
    reg length = rcx     // legal: previous binding ended
    mov length, 20
}
```

### Optional No-Spill Symbolic Register Allocation (`auto`)

```asm
reg tmp: u64 = auto
reg acc: u64 = auto(callee_saved)
reg idx: u64 = auto(caller_saved, exclude: rax, rdx)
```

`asmwise` allocates physical registers over live intervals respecting ABI constraints, call-crossing lifetimes, and `exclude:` lists. Following Jasmin's philosophy, **no implicit spilling ever occurs** — if registers are exhausted, assembly fails with `E0303` so you can explicitly spill to a `local` slot or narrow a scope.

---

## 8. Functions, ABIs & Automatic Stack Frames

```asm
extern fn malloc(size: usize)
    -> owned<void> @ rax
    abi(sysv64)
    fails(rax == 0)
    must_check

pub fn item_new(val: u64 @ rdi)
    -> owned<Item> @ rax
    abi(sysv64)
    frame(auto)
{
    local saved: u64
    mov [saved], val
    ...
    return
}
```

### Supported Calling Conventions (`abi(...)`)

| ABI | Arch | Int Args | FP Args | Int Ret | Stack Align | Red Zone | Shadow Space |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `sysv64` | x86-64 | `rdi, rsi, rdx, rcx, r8, r9` | `xmm0..xmm7` | `rax, rdx` | 16 | 128 | 0 |
| `win64` | x86-64 | `rcx, rdx, r8, r9` | `xmm0..xmm3` | `rax` | 16 | 0 | 32 |
| `aapcs64` | AArch64 | `x0..x7` | `d0..d7` | `x0, x1` | 16 | 0 | 0 |
| `apple_arm64` | AArch64 | `x0..x7` | `d0..d7` | `x0, x1` | 16 | 128 | 0 |
| `win_arm64` | AArch64 | `x0..x7` | `d0..d7` | `x0, x1` | 16 | 0 | 0 |

*(Note: `x18` is reserved on `apple_arm64` and `win_arm64`.)*

### Function Attributes
- `abi(<name>)`: calling convention (defaults to target triple's default ABI; incompatible ABI emits `E0400`)
- `frame(auto | none | manual)`: `frame(auto)` computes aligned `local` offsets, reserves ABI shadow space, emits a prologue/epilogue and CFI/SEH unwind ops on `return`. It saves and restores **only the frame pointer** (`rbp`; on AArch64 `x29` and `x30`). If the body writes any other callee-saved register, save it yourself, for example with `save rbx, r12` after entry and `restore rbx, r12` before each `return`; the stack check (`E0403`) verifies that you did. Declaring `local` without `frame(auto)` emits `E0406`.
- `fails(<pred>)`: declares failure condition (`fails(rax == 0)`, `fails(rax <s 0)`, `fails(rax == -1)`, `fails(carry)`)
- `must_check`: requires callers to check the failure condition (`E0504`)
- `clobbers(...)`: declares extra clobbered registers/flags
- `acquires(lock)` / `releases(lock)` / `requires_lock(lock)`: concurrency lock contracts
- `unchecked(...)`: granularly suppresses named verifiers for the function
- `optimize`: enables opt-in `-O1` passes for this function

---

## 9. Machine Instructions, Typed Memory, Pseudo-Ops & Sugar

### Native Instruction Syntax
- **x86-64**: Intel destination-first syntax (`mov dst, src`, `add rax, rbx`, `lea rax, [rdi + rsi*8 + 16]`, `addsd xmm0, xmm1`, `lock_add [rdi], rax`, `lock_cmpxchg [rdi], rbx`, `mfence`, `syscall`, `endbr64`).
- **AArch64**: ARM UAL destination-first syntax (`add x0, x1, x2`, `subs x2, x0, #10`, `ldr x0, [x1, #16]`, `stp x29, x30, [sp, #-16]!`, `ldp x29, x30, [sp], #16`, `fadd d0, d1, d2`, `ldar x0, [x1]`, `stlr x0, [x1]`, `ldaddal x0, x1, [x2]`, `b.eq .done`, `cbz x0, .done`).

### Typed Memory Operands
When a register is typed as `ptr<Struct>` or `owned<Struct>`:

```asm
reg obj: ptr<PyObject> = rdi
mov eax, [obj.ob_ref_local]   // OK: field is u32 (4 bytes), eax is 32-bit
mov rax, [obj.ob_ref_local]   // ERROR [E0204]: 4-byte field vs 8-byte register
```

Explicit size prefixes (`byte`, `word`, `dword`, `qword`) remain available for untyped pointers (`mov qword [rax], 1`).

### Semantic Pseudo-Instructions

| Pseudo-op | x86-64 Expansion | AArch64 Expansion |
| --- | --- | --- |
| `zero r` | `xor r32, r32` (clears flags) | `mov r, xzr/wzr` |
| `zero.noflags r` | `mov r32, 0` (preserves flags) | `mov r, xzr/wzr` |
| `br.zero r, .lbl` | `test r, r` + `jz .lbl` | `cbz r, .lbl` |
| `br.nonzero r, .lbl` | `test r, r` + `jnz .lbl` | `cbnz r, .lbl` |
| `br.eq a, b, .lbl` | `cmp a, b` + `je .lbl` | `cmp a, b` + `b.eq .lbl` |
| `br.ne a, b, .lbl` | `cmp a, b` + `jne .lbl` | `cmp a, b` + `b.ne .lbl` |
| `add.checked a, b, .ovf` | `add a, b` + `jo .ovf` | `adds a, a, b` + `b.vs .ovf` |
| `save r1, r2, ...` | `push r1; push r2; ...` | paired `stp r1, r2, [sp, #-16]!` (pads odd count with `xzr`) |
| `restore r1, r2, ...` | `...; pop r2; pop r1` (reverse order) | reverse paired `ldp r1, r2, [sp], #16` |
| `swap a, b` | `xchg a, b` | — |
| `atomic.add [m], v` | `lock add [m], v` | `ldaddal v, xzr, [m]` |
| `atomic.sub [m], v` | `lock sub [m], v` | — |
| `atomic.load dst, [m]` | `mov dst, [m]` (atomic-marked) | `ldar dst, [m]` |
| `atomic.store [m], src` | `mov [m], src` (atomic-marked) | `stlr src, [m]` |

### Algebraic Assignment Sugar

Constrained 1-to-1 instruction shorthands (no hidden temporaries):
- `dst = src` -> `mov dst, src`
- `dst += src` -> `add dst, src` (x86-64) / `add dst, dst, src` (aarch64)
- `dst -= src`, `dst &= src`, `dst |= src`, `dst ^= src`

---

## 10. Structured Control Flow & Typed Calls

### `if` / `else`, `while`, `loop`, `break`, `continue`

```asm
if rdi <s 0 unlikely {
    mov rax, -1
} else if rdi == 0 {
    zero rax
} else {
    mov rax, 1
}

while rcx != 0 {
    add rax, rcx
    dec rcx
}

if carry {
    inc rdx
}
```

- `unlikely` marks the branch block cold (`is_cold = true`) for `-O1` hot/cold layout.
- Conditions must be a single register/immediate comparison (`==`, `!=`, `<s`, `<=s`, `>s`, `>=s`, `<u`, `<=u`, `>u`, `>=u`) or `carry`. Arbitrary nested expressions requiring hidden temporaries are disallowed.
- Raw labels and jumps remain fully legal alongside structured control flow.

### `match`

```asm
match opcode {
    OP_ADD => {
        cur += arg
    }
    OP_SUB => .handle_sub
    else => .invalid
}
```

### Typed Calls & Parallel-Move Resolution

```asm
call c_sub(rsi, rdi)                // detects cycle (rdi<-rsi, rsi<-rdi) and emits `xchg rdi, rsi`!
call malloc(sizeof(Item)) -> item else .oom
ignore_result call flush_cache()
call raw_symbol                     // raw machine call remains available
```

---

## 11. Custom Execution Contexts & Handlers

First-class custom register/entry/exit environments (e.g., bytecode VMs, kernel trap handlers, coroutines):

```asm
context PythonVM {
    entry: jump
    stack_alignment: 16
    pinned ip:    ptr<u8> @ rbx
    pinned frame: ptr<Frame> @ r12
    input  arg:   u32 @ ecx
    scratch: rax, rcx, rdx
    exit: dispatch, vm_return
}

handler op_nop in PythonVM {
    ; ip, frame, and arg are already bound and typed
    nop
    jmp dispatch
}
```

`ContextVerifyPass` verifies (`E0405`) that handlers preserve all `pinned` registers and exit exclusively through declared `exit:` targets (rejecting accidental `ret` or unknown jumps).

---

## 12. Hygienic Typed Macros & `comptime` Metaprogramming

### Hygienic Typed AST Macros

```asm
pub macro INCREF(target: reg) clobbers(flags) {
.retry:
    add target, 1
    jnz .retry
}
```

- Parameter kinds: `reg` / `register`, `operand`, `writable_operand`, `imm`, `label`, `type` (validated with `E0122`).
- Internal `.labels` are hygienically renamed (`__m<id>_<name>`) per invocation so multiple expansions never collide.
- Declared `clobbers(...)` (`flags`, `caller_saved`, or physical registers) propagate directly to the liveness and flag verifiers.
- Expansion recursion is bounded (`E0121`).

### Structured `comptime` Evaluation & Reflection

```asm
comptime if is_x86_64 {
    mov rax, 1
} else {
    mov x0, #1
}

comptime for f in fields(PyObject) {
    ; f.offset and f.size are compile-time constants for each struct field
    nop
}
```

Built-in compile-time reflection values:
- `sizeof(T)`, `alignof(T)`, `offsetof(T, field)`, `fields(T)`
- `is_x86_64`, `is_aarch64`, `is_linux`, `is_macos`, `is_windows`
- Note: `comptime if` is supported both at module top-level (conditional declarations) and inside function bodies; `comptime for` is supported inside function bodies.

---

## 13. Static Verification Suite & Escape Hatches

All verifiers run **by default** inside every `fn` and `handler`. Each one checks a specific model of the machine state, one function at a time; none of them is a proof of correctness. [`LIMITATIONS.md`](LIMITATIONS.md) lists, per verifier, the known gaps.

1. **Stack & ABI Verification (`E0401`–`E0404`):** Consistent stack depth across CFG merge points, 16-byte stack alignment at every `call`, and zero net stack depth at every exit. Callee-saved registers are checked **by value**: the verifier tracks which register's entry value each register and each known stack slot holds, and at every `ret` or tail jump (a jump to a label outside the function) each callee-saved register must hold its own entry value.
   ```asm
   pub fn swapped() abi(sysv64) {
       push rbx
       push r12
       pop rbx      // rbx now holds r12's entry value
       pop r12
       ret          // ERROR [E0403]: 'rbx' holds the entry value of 'r12'; ...
   }
   ```
   Saving to another register (`mov rax, rbx` ... `mov rbx, rax`), to `[rsp + k]`, to the Win64 home area, or to the SysV red zone is accepted. So are frame-pointer epilogues (`mov rsp, rbp`, `leave`, `lea rsp, [rbp - k]`, `mov sp, x29`).
2. **Register Liveness & Clobbers (`E0500`–`E0501`):** Rejects reading uninitialized registers and using caller-saved bindings invalidated by calls or clobbering macros (with multi-span diagnostics pointing to both sites). Call arguments and return values are not yet checked (see `LIMITATIONS.md`).
3. **Per-Bit CPU Flag Tracking (`E0502`–`E0503`):** Applies to flags bound to a named handle (`-> f`); plain flag reads without a handle are not checked.
   ```asm
   add rax, rbx -> sum_flags
   inc rcx                    // x86-64 `inc` preserves CF!
   jc sum_flags, .carry       // VALID
   je sum_flags, .zero        // ERROR [E0502]: `inc` overwrote ZF!
   ```
4. **Mandatory Error-Return Checking (`E0504`):** `must_check` calls must be tested + branched, handled with `else .err`, or explicitly bypassed with `ignore_result`. `else .err` is the reliable form: a hand-written `test`/branch is currently accepted on both branch targets.
5. **Linear Resource Ownership (`E0600`–`E0601`):** `owned<T>` results must be consumed by a `consume<T>` parameter of a typed call or returned by an `owned<T>` function on every path; use after consume/move is rejected. Use typed calls (`call drop(obj)`): untyped calls do not consume.
6. **Refinement Checking (`E0602`):** Nullable pointers from `fails(rax == 0)` calls cannot be dereferenced until refined non-null.
7. **Concurrency & Lock Verification (`E0603`–`E0605`):** Enforces atomic instructions/pseudo-ops on `atomic<T>` fields, holding the required mutex for `guarded(mutex)` fields and `requires_lock(mutex)` calls, and rejects double-lock, double-unlock, and leaked locks on return.

### Granular Escape Hatches

For intentionally low-level routines (context switches, trampolines, irreducible hand-tuned loops):

```asm
unchecked(stack, liveness) {
    ; suppresses ONLY stack and liveness checks inside this block
    push rbx
    ret
}

raw_asm {
    ; bypasses all static verifiers and opt-in optimizations
    nop
}
```

Valid check names in `unchecked(...)`: `stack`, `liveness`, `flags`, `locks`, `ownership`, `results`, `refinement`, `all`. `unchecked(...)` may also be placed on a `fn` or `handler` declaration.

---

## 14. Advisory Lints & Opt-In Optimizer (`-O1`)

### Advisory Microarchitecture Warnings (Never Rewrite Code)
- `W0001`: Partial-register write (e.g., 8-bit/16-bit write on x86-64)
- `W0002`: Suboptimal 64-bit zeroing (`mov r64, 0` — prefer `zero r` or `zero.noflags r`)
- `W0003`: Redundant self-move (`mov r, r`)
- `W0004`: Unreachable block after unconditional control transfer

### Opt-In Safe Optimizer (`-O1`, `fn ... optimize`, or `optimize { ... }`)
1. Eliminates redundant `mov r, r` self-moves
2. Shortens x86-64 encodings (`mov r64, 0` -> `xor r32, r32` when no flag handle is live; `mov r64, imm32u` -> `mov r32, imm32u`)
3. Removes unreachable dead blocks (DCE)
4. Eliminates redundant `jmp .next` / `b .next` fallthrough jumps
5. Relocates `unlikely` (`is_cold`) blocks to the tail of the function (hot/cold layout)

---

## 15. Debug Info, Unwind Tables & C Interoperability

By default (unless `-g0` / `--no-debug` is passed), `asmwise` emits full native unwind and debug metadata via LLVM MC:
- **Linux ELF64:** `.eh_frame` CFI + DWARF v5 (`.debug_info`, `.debug_abbrev`, `.debug_line`, `.debug_str`)
- **macOS Mach-O64:** `__LD,__compact_unwind` + `__TEXT,__eh_frame` + DWARF v5 (`__debug_info`, `__debug_line`) + automatic `_` symbol prefixing
- **Windows PE/COFF64:** Win64 / WinARM64 SEH (`.pdata`, `.xdata`) + DWARF v5

### Linking with C Example (Linux x86-64)

```bash
./build/asmwise --target x86_64-linux-elf -o math.o math.aw
clang main.c math.o -o app
./app

# Inspect DWARF v5 and CFI unwind frames
readelf --debug-dump=info,decodedline,frames math.o
```

---

## 16. Complete Diagnostics Catalog

| Code | Severity | Category | Description |
| --- | --- | --- | --- |
| `E0001` | error | lexer | Unexpected character in input |
| `E0002` | error | lexer | Unterminated string, char, or block comment |
| `E0003` | error | lexer | Invalid integer literal |
| `E0010`–`E0015` | error | parser | Unexpected token, missing identifier/type/expr/operand, invalid modifier |
| `E0100`–`E0101` | error | import | Missing imported file; cyclic module import |
| `E0110`–`E0112` | error | comptime | Non-constant expression; `static_assert` failed; div/mod by zero or overflow |
| `E0120`–`E0122` | error | macro | Unknown macro / arity mismatch; recursion depth exceeded; typed param mismatch |
| `E0200`–`E0201` | error | type | Undefined symbol/type; duplicate declaration |
| `E0202`–`E0207` | error | type | Struct overlap/explicit offset error; unknown field; memory width mismatch (`E0204`); invalid static initializer (`E0205`); bitstruct width/overlap (`E0206`); signature mismatch |
| `E0300`–`E0303` | error | register | Unknown physical reg; alias collision (`E0301`); invalid subreg (`E0302`); no-spill regalloc exhaustion (`E0303`) |
| `E0400`–`E0406` | error | abi/stack | Incompatible ABI; stack merge mismatch (`E0401`); call misalignment (`E0402`); callee-saved register not holding its entry value at `ret`/tail jump (`E0403`); non-zero depth at `ret`/tail jump (`E0404`); context contract violation (`E0405`); `local` without `frame(auto)` (`E0406`) |
| `E0500`–`E0504` | error | liveness/flags | Uninitialized register (`E0500`); use-after-clobber (`E0501`); clobbered CPU flag handle (`E0502`); undefined flag bit read (`E0503`); unchecked `must_check` return (`E0504`) |
| `E0600`–`E0605` | error | phase6 | Owned resource leak (`E0600`); use-after-consume (`E0601`); unrefined nullable/tag use (`E0602`); non-atomic access to `atomic<T>` (`E0603`); missing lock for `guarded`/`requires_lock` (`E0604`); lock leak/double-lock/double-unlock (`E0605`) |
| `E0700`–`E0703` | error | encode/obj | Unknown mnemonic/operands (`E0700`); imm/branch out of range (`E0701`); unresolved local label (`E0702`); object write/reloc failure (`E0703`) |
| `W0001`–`W0004` | warning | lint | Partial-register write; suboptimal zeroing; redundant self-move; unreachable block |
