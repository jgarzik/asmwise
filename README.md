# `asmwise`

**A strongly typed, statically verified, zero-overhead native assembler for x86-64 and aarch64.**

`asmwise` occupies the space between traditional assemblers (NASM, GAS) and systems languages (C, Rust, Zig). You retain complete, predictable authority over every physical register, stack slot, flag, and emitted machine instruction — while the assembler performs static verification across every control-flow path to eliminate stack corruption, register clobbers, field-width mismatches, unchecked error returns, resource leaks, and lock violations at assembly time.

> **Version:** `0.5.0` · **Website:** [asmwise.io](https://asmwise.io) · **Status:** Complete v1 language & toolchain implementation (Phases 1–6) validated across x86-64 & aarch64 and ELF64 / Mach-O64 / PE-COFF64, including the multi-syntax [`asm2aw`](docs/ASM2AW.md) translator and GNU/macOS `as`-compatible CLI. Read the [Formal Language Specification](spec/SPEC.md) (Single Source of Truth), [User Guide](docs/USER_GUIDE.md), [`asm2aw` Guide](docs/ASM2AW.md), or [DESIGN.md](DESIGN.md).

---

## Why `asmwise`?

- **Zero-cost abstractions:** Types, register bindings, flag handles, ownership obligations, and lock contracts vanish completely at assembly time.
- **Predictable machine code:** Default mode emits the exact instructions you write — no hidden register spills, no surprise rewrites. Safe optimizations are strictly opt-in (`-O1` / `optimize`).
- **Native multi-target & cross-platform:** Direct table-driven **x86-64** and **aarch64** machine-code encoders feeding **LLVM MC** to emit **ELF64**, **Mach-O64**, and **PE/COFF64** object files with default-on **DWARF v5**, **Win64/WinARM64 SEH**, and **Mach-O compact unwind**.
- **Massively table-driven:** Instruction encodings, register/subregister hierarchies, ABI contracts, pseudo-ops, and diagnostics live in literal TOML/CSV data files compiled into `constexpr` C++23 tables.
- **Zero runtime dependencies:** Built in C++23 (`-fno-exceptions -fno-rtti`) with a plain GNU `Makefile`, LLVM MC for `.o` output, and Python 3.12 stdlib codegen. Tested in CI on Linux, macOS, and Windows.

---

## A Taste of `.aw`

```asm
struct Item layout(explicit) {
    value: u64 @ 0
    flags: u64 @ 8
}

static_assert sizeof(Item) == 16

extern fn malloc(size: usize)
    -> owned<void> @ rax
    abi(sysv64)
    fails(rax == 0)
    must_check

pub fn item_new(value: u64 @ rdi)
    -> owned<Item> @ rax
    abi(sysv64)
    frame(auto)
{
    local saved_value: u64

    mov [saved_value], value

    call malloc(sizeof(Item)) else .error
    reg item: owned<Item> = rax

    mov rcx, [saved_value]
    mov [item.value], rcx
    mov [item.flags], 0

    return
.error:
    zero rax
    return
}
```

Every instruction is still yours — yet `asmwise` verifies stack alignment, callee-saved preservation, register liveness across the `malloc` call, struct field widths, error-return checking, and ownership transfer on every exit path, while automatically emitting unwind & DWARF v5 debug info.

---

## Key Language Features

- **Named, lexically scoped registers & subregisters** (`reg count: u64 = rax`, `count.u32`, `scope { ... }`) + optional no-spill symbolic allocation (`reg tmp = auto(caller_saved)`).
- **Typed memory & aggregates:** `struct`, `union`, `enum`, `bitstruct`, explicit `@ offset` layouts, `static_assert`, field-width verification on `[obj.field]`, and typed static/dispatch-table initializers.
- **First-class functions & ABIs:** `sysv64`, `win64`, `aapcs64`, `apple_arm64`, `win_arm64`, automatic stack frames (`frame(auto)`), and custom execution environments (`context` / `handler`).
- **Static verification suite** (checked by default, with granular `unchecked(...)` / `raw_asm` escape hatches):
  - Control-flow stack depth, alignment, callee-saved, and tail-call verification
  - Register use-before-init, use-after-clobber, and subregister alias-collision detection
  - Per-bit CPU flag def-use tracking (`RFLAGS` on x86-64, `NZCV` on aarch64)
  - Mandatory error-return handling (`fails(...) must_check`, `call ... else`, `ignore_result`)
  - Linear resource ownership (`owned<T>`, `consume<T>`)
  - Tag & nullability refinement across `match` and conditional branches
  - Concurrency contracts (`atomic<T>`, `guarded(mutex)` lock-set checking)
- **Structured control flow & semantic pseudo-ops:** `if`/`else`/`while`/`loop`/`match`, typed `call f(a, b)` with safe parallel-move resolution, and table-driven pseudo-instructions (`zero`, `br.zero`, `save`/`restore`, `atomic.add`, etc.).
- **Hygienic typed macros & `comptime`:** Typed AST macros with explicit `clobbers(...)` effects plus `comptime if`/`comptime for` reflection over `fields(T)`, `sizeof`, `offsetof`, and target metadata.
- **Semantic module imports:** `import "defs.aw"` parsed once and deduplicated (no textual preprocessor).

---

## Building & Testing

### Requirements
- C++23 compiler: **Clang 18+** or **GCC 13+**
- **GNU Make**
- **LLVM 18+ dev libraries** (`llvm-config`, MC object writer for ELF64/Mach-O64/PE-COFF64)
- **Python 3.12+** (stdlib only — `tomllib`, `csv`)
- *(Optional, for differential encoder & e2e tests)* `llvm-mc`, `nasm`, `aarch64-linux-gnu-as`, `readelf`, `llvm-objdump`

### Commands

```bash
# Build (debug by default; pass BUILD=release or CXX=g++ as desired)
make

# Run the complete verification suite
make test

# Individual test suites
make test-unit      # Zero-dep C++23 unit & IR/pass tests
make test-diag      # Negative diagnostic tests (every static check & error code)
make test-diff      # Byte-for-byte differential encoding oracle vs llvm-mc/nasm/aarch64-as
make test-e2e       # End-to-end assemble -> link -> run & ELF/Mach-O/COFF structural checks
make test-coverage  # Verifies aggregate tests exercise all language features & diagnostic codes
make test-spec      # Verifies executable PEG grammar, differential parser fuzzer, spec sync & rule traceability
```

### Example CLI Usage

```bash
# Assemble x86-64 Linux ELF64 object (with DWARF v5 + .eh_frame by default)
./build/asmwise --target x86_64-linux-elf -o foo.o foo.aw

# Assemble aarch64 macOS Mach-O64 object (with compact unwind + DWARF v5)
./build/asmwise --target aarch64-macos-macho -o foo.o foo.aw

# Assemble x86-64 Windows PE/COFF64 object (with Win64 SEH .pdata/.xdata)
./build/asmwise --target x86_64-windows-coff -o foo.obj foo.aw

# Inspect lowered assembly or IR, or run static checks only
./build/asmwise --check foo.aw
./build/asmwise --emit-asm foo.aw
./build/asmwise --dump-mir --dump-cfg foo.aw

# Drop-in GNU/macOS `as` mode (accepts standard OS `as` flags and auto-translates .s/.S/.asm/.nasm)
clang -O2 -S -o - foo.c | ./build/asmwise --64 --noexecstack -o foo.o -
./build/asmwise --64 -g --gdwarf-5 -I include/ --defsym STEP=8 -o kernel.o kernel.S

# Standalone multi-syntax assembly translator (GAS AT&T/Intel/AArch64, NASM, MASM, armasm64 -> .aw)
./build/asm2aw input.asm -o input.aw --stats
./build/asm2aw --dialect=nasm -I include/ --out-dir out_aw/ src/*.asm
```

---

## Documentation & Formal Specification

- **[Formal Language Specification](spec/SPEC.md)** — Authoritative Single Source of Truth with traceable `r[aw.*]` normative rules, formal verifier lattices, and CI-synced tables backed by [spec/lexical.toml](spec/lexical.toml), [spec/grammar.peg](spec/grammar.peg), and [spec/conformance.toml](spec/conformance.toml).
- **[User Guide & Language Reference](docs/USER_GUIDE.md)** — Practical tutorial & reference for `.aw` syntax, types, ABIs, pseudo-ops, macros, `comptime`, static verification, `-O1` passes, debug/unwind output, OS `as` CLI compatibility, and all diagnostics.
- **[`asm2aw` Multi-Syntax Translator Guide](docs/ASM2AW.md)** — Translating GAS (AT&T/Intel/AArch64 across Linux/macOS/Windows), NASM/YASM, MASM/ML64, and MSVC `armasm64` sources into `.aw`, including `-I`/`-D`/`-U`/`-E`, `--out-dir` batch workflows, and benchmarks.
- **[Architecture & Design Blueprint](DESIGN.md)** — Compiler pipeline, C++23 arena/concept idioms, TOML/CSV codegen tables, and milestones.
- **[Original Design Notes](notes.md)** — Motivation and prior-art survey.

## Architecture Overview

See [DESIGN.md](DESIGN.md) for the full architecture, repository layout, TOML/CSV table schemas, C++23 idioms, and implementation milestones (M0–M4).

```text
data/*.{toml,csv} ──(Python3 codegen)──► build/gen/*.hpp (constexpr C++23 tables)
                                                    │
.aw source ─► Lexer/Pratt Parser ─► AST ─► Comptime/Macros/Sema ─► HIR
   ─► Arch Lowering ─► Mir<Arch> (CFG, RegAlloc, Verifiers, Opt-in -O1, Layout)
   ─► Table-Driven Encoder ─► ObjectFile + DWARF v5 / SEH / Compact Unwind
   ─► ELF64 | Mach-O64 | PE/COFF64
```

---

## License

`asmwise` is free software licensed under the **GNU General Public License v3.0** — see [LICENSE](LICENSE) for details.
