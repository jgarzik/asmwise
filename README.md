# `asmwise`

**An assembler for x86-64 and aarch64 with types, contracts, and static checks.**

You write ordinary assembly: you pick every register, every instruction, and every stack
slot, and `asmwise` emits exactly those instructions. On top of that you can declare
types, struct layouts, calling conventions and contracts (for example "this function can
fail and the caller must check", or "this pointer must be freed"). `asmwise` then checks
each function on every control-flow path for mistakes such as stack imbalance,
callee-saved registers that are not restored, reads of clobbered registers, unchecked
error returns, and leaked resources.

> **Version:** `0.5.0` · **Website:** [asmwise.io](https://asmwise.io)
>
> **Status: early and experimental.** The checks catch many common mistakes, but they are
> not a proof of correctness, and each one has known gaps. Read
> [**docs/LIMITATIONS.md**](docs/LIMITATIONS.md) before relying on them. Bug reports with
> a small failing program are very welcome.

---

## Example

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

What is checked here: the stack depth is zero and SP is 16-byte aligned at the `malloc`
call; callee-saved registers are unchanged on both `return`s; `rcx` and the local are
not read before they are written; `[item.value]` is accessed with an 8-byte register;
the `must_check` result of `malloc` is handled (`else .error`); and the `owned<Item>` is
returned on every path. `frame(auto)` builds the prologue/epilogue and unwind info. It
saves only the frame pointer; any other callee-saved register you write must be saved
with `save`/`restore` (or `push`/`pop`), and the checker verifies that.

Here is a mistake the checker reports, restoring callee-saved registers in the wrong
order:

```text
$ cat swap.aw
pub fn f() abi(sysv64) {
    push rbx
    push r12
    pop rbx
    pop r12
    ret
}
$ asmwise --check swap.aw
error[E0403]: callee-saved register not preserved at return from 'f': 'rbx' holds the entry value of 'r12'; 'r12' holds the entry value of 'rbx'
 --> swap.aw:6:5
  |
6 |     ret
  |     ^^^
  = help: restore each callee-saved register from the slot it was saved to (pop / ldp in the reverse order of push / stp)
```

---

## What the checks cover

Each check runs by default. You can switch it off for a block or a function with
`unchecked(...)`, or for raw code with `raw_asm { ... }`.

| Check | Codes | What it looks at |
| --- | --- | --- |
| Stack & ABI | `E0401`–`E0404` | Consistent stack depth at merges; call-site alignment; zero depth and callee-saved registers holding their entry values at every `ret` and tail jump (tracked by value through registers and stack slots) |
| Register liveness | `E0500`–`E0501` | Reads of never-written registers; reads of registers clobbered by a call, `syscall` or macro |
| CPU flags | `E0502`–`E0503` | Flags bound to a named handle (`cmp a, b -> f` … `je f, .x`), tracked per bit |
| Result checking | `E0504` | `must_check` results handled with `else`, `ignore_result`, or a test |
| Ownership | `E0600`–`E0601` | `owned<T>` values consumed or returned on every path; no use after consume |
| Nullability | `E0602` | Nullable results refined before dereference |
| Locks & atomics | `E0603`–`E0605` | Atomic access to `atomic<T>` fields; required locks held; lock balance |
| Field widths & aliases | `E0204`, `E0301` | Register width matches typed field; no overlapping live register bindings |

The stack check is also tested against a concrete emulator on thousands of randomly
generated programs (`tests/unit/test_verify_stack_fuzz.cpp`). The other checks are
covered by hand-written tests only, and [docs/LIMITATIONS.md](docs/LIMITATIONS.md) lists
their known false accepts and false rejects.

## Other features

- **Targets:** x86-64 and aarch64, emitting ELF64, Mach-O64 and PE/COFF64 objects via
  LLVM MC, with DWARF v5 debug info and unwind tables (`.eh_frame`, Win64/WinARM64 SEH,
  Mach-O compact unwind) on by default.
- **Calling conventions:** `sysv64`, `win64`, `aapcs64`, `apple_arm64`, `win_arm64`;
  typed calls `call f(a, b)` with argument moves resolved for you.
- **Language:** named registers (`reg count: u64 = rax`), structs/unions/enums/
  bitstructs with checked layouts, `static_assert`, structured `if`/`while`/`loop`/
  `match`, pseudo-ops (`zero`, `save`/`restore`, `atomic.add`, ...), typed macros with
  declared clobbers, `comptime` reflection, and `import`.
- **Instruction coverage:** a subset of each ISA, defined in `data/isa/*.csv`.
  `make test-diff` compares encodings byte for byte against `llvm-mc`, `nasm` or
  `aarch64-linux-gnu-as`. Forms outside the tables are rejected (`E0700`).
- **Optimizations are opt-in.** By default the output is exactly what you wrote.
  `-O1` / `optimize` enables a few small, safe rewrites.
- **Existing code:** `asmwise` accepts standard GNU/macOS `as` command-line flags and
  translates `.s`/`.S` input. The separate `asm2aw` tool converts GAS, NASM, MASM and
  armasm64 sources to `.aw` ([guide](docs/ASM2AW.md)).

---

## Building & Testing

### Requirements
- C++23 compiler: **Clang 18+** or **GCC 13+**
- **GNU Make**
- **LLVM 18+ dev libraries** (`llvm-config`; used for object-file writing)
- **Python 3.12+** (standard library only; used for code generation from the tables)
- *(Optional, for differential encoder & e2e tests)* `llvm-mc`, `nasm`, `aarch64-linux-gnu-as`, `readelf`, `llvm-objdump`

### Commands

```bash
# Build (debug by default; pass BUILD=release or CXX=g++ as desired)
make

# Run all test suites
make test

# Individual test suites
make test-unit      # C++ unit tests, including the verifier tests
make test-diag      # Expected-error fixtures (tests/diagnostics/*.aw)
make test-diff      # Byte-for-byte encoding comparison vs llvm-mc/nasm/aarch64-as
make test-e2e       # Assemble, link and run, plus ELF/Mach-O/COFF structure checks
make test-coverage  # Every listed feature and diagnostic code appears in some test
make test-spec      # Grammar, doc snippets, and spec/test traceability stay in sync
```

CI runs on Linux, macOS and Windows.

### Example CLI Usage

```bash
# x86-64 Linux ELF64 object (DWARF v5 + .eh_frame by default)
./build/asmwise --target x86_64-linux-elf -o foo.o foo.aw

# aarch64 macOS Mach-O64 object (compact unwind + DWARF v5)
./build/asmwise --target aarch64-macos-macho -o foo.o foo.aw

# x86-64 Windows PE/COFF64 object (Win64 SEH .pdata/.xdata)
./build/asmwise --target x86_64-windows-coff -o foo.obj foo.aw

# Static checks only, or inspect the lowered code
./build/asmwise --check foo.aw
./build/asmwise --emit-asm foo.aw
./build/asmwise --dump-mir --dump-cfg foo.aw

# GNU/macOS `as`-compatible mode (standard `as` flags; .s/.S/.asm/.nasm input is translated)
clang -O2 -S -o - foo.c | ./build/asmwise --64 --noexecstack -o foo.o -
./build/asmwise --64 -g --gdwarf-5 -I include/ --defsym STEP=8 -o kernel.o kernel.S

# Translate other assembly dialects to .aw
./build/asm2aw input.asm -o input.aw --stats
./build/asm2aw --dialect=nasm -I include/ --out-dir out_aw/ src/*.asm
```

---

## Documentation

- **[Limitations](docs/LIMITATIONS.md)**: what each check catches and what it misses.
- **[User Guide](docs/USER_GUIDE.md)**: syntax, types, ABIs, pseudo-ops, macros,
  `comptime`, the checks, `-O1`, debug/unwind output, `as` compatibility, and all
  diagnostics.
- **[Language Specification](spec/SPEC.md)** (draft): rules with `r[aw.*]` IDs that are
  mapped to tests, the verifier models, and tables generated from
  [spec/lexical.toml](spec/lexical.toml), [spec/grammar.peg](spec/grammar.peg) and
  [spec/conformance.toml](spec/conformance.toml).
- **[`asm2aw` Guide](docs/ASM2AW.md)**: translating GAS, NASM/YASM, MASM/ML64 and
  armasm64 sources.
- **[Design](DESIGN.md)**: compiler pipeline, table formats, and internals.
- **[Original Design Notes](notes.md)**: motivation and prior-art survey.

## Architecture Overview

```text
data/*.{toml,csv} ──(Python3 codegen)──► build/gen/*.hpp (constexpr C++23 tables)
                                                    │
.aw source ─► Lexer/Pratt Parser ─► AST ─► Comptime/Macros/Sema ─► HIR
   ─► Arch Lowering ─► Mir<Arch> (CFG, RegAlloc, Verifiers, Opt-in -O1, Layout)
   ─► Table-Driven Encoder ─► ObjectFile + DWARF v5 / SEH / Compact Unwind
   ─► ELF64 | Mach-O64 | PE/COFF64
```

See [DESIGN.md](DESIGN.md) for details.

---

## License

`asmwise` is free software licensed under the **GNU General Public License v3.0**. See
[LICENSE](LICENSE) for details.
