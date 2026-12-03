# `asm2aw` — Multi-Syntax Assembly Translator

`asm2aw` is a standalone, high-throughput, zero-LLVM-dependency translator that converts existing **x86-64** and **AArch64** assembly sources across **Linux**, **macOS**, and **Windows** dialects into valid `asmwise` (`.aw`) source files.

It also powers `asmwise`'s transparent drop-in `as` mode: passing `.s`, `.S`, `.asm`, `.nasm`, or `.yasm` files directly to `asmwise` automatically invokes `asm2aw` in memory before assembling.

---

## Supported Dialects & Platforms

| Dialect | `--dialect` / `-x` values | Arch | Platforms / Object Formats | Default Inferred ABI |
| --- | --- | --- | --- | --- |
| **GNU AS (AT&T)** | `gas-att`, `att`, `x86_64-att` | x86-64 | Linux ELF, macOS Mach-O, Windows COFF | `sysv64` (or `win64` on COFF) |
| **GNU AS (Intel)** | `gas-intel`, `intel`, `x86_64-intel` | x86-64 | Linux ELF, macOS Mach-O, Windows COFF | `sysv64` (or `win64` on COFF) |
| **GNU AS (AArch64)** | `gas-aarch64`, `aarch64`, `arm64` | AArch64 | Linux ELF, macOS Mach-O (`@PAGE`/`@PAGEOFF`), Windows COFF | `aapcs64` / `apple_arm64` / `win_arm64` |
| **NASM / YASM** | `nasm`, `yasm` | x86-64 | Linux ELF, macOS Mach-O, Windows COFF | `sysv64` (or `win64`) |
| **MASM / ML64 / UASM** | `masm`, `ml64`, `uasm` | x86-64 | Windows PE/COFF64 | `win64` |
| **MSVC `armasm64`** | `armasm64`, `msvc-arm64` | AArch64 | Windows PE/COFF64 | `win_arm64` |
| **Auto-detect** | `auto` *(default)* | x86-64 / AArch64 | All of the above | Inferred from dialect + OS markers |

---

## CLI Reference

```text
Usage: asm2aw [options] <input.s | -> [input2.s ...]
```

| Flag | Description |
| --- | --- |
| `-x`, `--dialect <d>` | Input dialect (`auto`, `gas-att`, `gas-intel`, `gas-aarch64`, `nasm`, `yasm`, `masm`, `ml64`, `uasm`, `armasm64`); supports `--dialect=<d>` and `-x<d>` |
| `--abi <abi>` | Override emitted function ABI (`sysv64`, `win64`, `aapcs64`, `apple_arm64`, `win_arm64`); supports `--abi=<abi>` |
| `--target <triple>` | Infer ABI from an `asmwise` target triple (e.g. `x86_64-windows`, `aarch64-macos`); supports `--target=<triple>` |
| `-I`, `--include <dir>` | Add include search directory for `#include`, `.include`, `%include`, `INCLUDE`, `GET` (repeatable; supports `-I<dir>`, `--include=<dir>`) |
| `-D NAME[=VAL]` | Define a preprocessor macro or constant (repeatable; value defaults to `1`; supports `-DNAME=VAL` and `-D NAME=VAL`) |
| `-U NAME` | Undefine a built-in (`__ELF__`, `_WIN64`, `_M_ARM64`, etc.) or CLI-defined macro (repeatable; supports `-UNAME` and `-U NAME`) |
| `-E` | Preprocess only: expand macros, includes, and conditionals and emit raw assembly without translating to `.aw` |
| `-o`, `--output <file>` | Output `.aw` file path, or `-` for stdout (default: stdout; merges multiple inputs into one module; supports `-o<file>` and `--output=<file>`) |
| `--out-dir <dir>` | Batch 1-to-1 mode: translate each input independently into `<dir>/<stem>.aw` without merging (auto-suffixes colliding stems) |
| `--no-comments` | Omit generator header and skipped-instruction comments |
| `--stats` | Print translation statistics (`lines`, `fns`, `labels`, `data`, `insts`, `dirs`) to stderr |
| `--strict` | Fail with non-zero exit code on any unsupported instruction instead of emitting a skipped-instruction comment |
| `-v`, `--verbose` | Print detected dialect per input plus translation stats to stderr |
| `-q`, `--quiet` | Suppress non-error stderr output |
| `-V`, `--version` | Print version information and exit |
| `--` | Stop option parsing; treat all remaining arguments as input paths |
| `-` | Read input assembly from stdin (also automatic when stdin is piped and no input paths are given) |
| `-h`, `--help` | Show help message |

---

## Common Workflows

### 1. Translate a Single File & Assemble

```bash
# Auto-detect dialect (GAS AT&T/Intel/AArch64, NASM, MASM, or armasm64)
./build/asm2aw input.S -o input.aw --stats
./build/asmwise --target x86_64-linux-elf -o input.o input.aw
```

### 2. Pipe Directly from Clang / GCC

```bash
# Inspect translated .aw on stdout
clang -O2 -S -o - foo.c | ./build/asm2aw -

# Or assemble directly via asmwise's drop-in `as` mode (no temp file needed!)
clang -O2 -S -o - foo.c | ./build/asmwise --64 --noexecstack -o foo.o -
```

### 3. Batch-Translate a Directory of Assembly Files

```bash
# 1-to-1 translation into out_aw/<stem>.aw with include dirs and defines
./build/asm2aw --dialect=nasm -I include/ -DARCH_X64=1 --out-dir out_aw/ --stats src/asm/*.asm
```

### 4. Debug Macro Expansion (`-E`)

```bash
# Expand NASM/GAS/MASM/armasm64 macros, includes, and conditionals only
./build/asm2aw -E -I include/ -DFOO=8 kernel.S
```

### 5. Cross-Platform Examples

```bash
# macOS Apple Silicon (Mach-O AArch64 with @PAGE/@PAGEOFF -> apple_arm64 ABI)
./build/asm2aw darwin_kernel.S -o darwin_kernel.aw
./build/asmwise --target aarch64-macos-macho -o darwin_kernel.o darwin_kernel.aw

# Windows x86-64 MASM / ML64 -> COFF64 object
./build/asm2aw blake3_sse2_x86-64_windows_msvc.asm -o blake3.aw
./build/asmwise --target x86_64-windows-coff -o blake3.obj blake3.aw

# Windows AArch64 MSVC armasm64 -> COFF64 object
./build/asm2aw context_arm64_pe_armasm.asm -o context.aw
./build/asmwise --target aarch64-windows-coff -o context.obj context.aw
```

---

## Dialect Features & Translation Behavior

### Preprocessing, Macros & Constant Folding
When a file contains no preprocessor directives and no `-D`/`-U` overrides, `asm2aw` takes a **zero-copy fast path** directly into the dialect parser. Otherwise, the built-in preprocessor handles:

- **C-style (all dialects):** `#include "..."`/`<...>`, `#define` (object-like and function-like), `#undef`, `#if`, `#ifdef`, `#ifndef`, `#elif`, `#else`, `#endif`, `defined(...)`, short-circuit `&&`/`||`.
- **GAS:** `.include`, `.equ`, `.set`, `.macro`/`.endm` (`\param`, `\()`, `\@`), `.rept`/`.endr`, `.irp`/`.endr`, `.if`/`.ifdef`/`.ifndef`/`.ifeq`/`.ifne`/`.ifb`/`.ifnb`/`.elseif`/`.else`/`.endif`.
- **NASM / YASM:** `%include`, `%define`, `%idefine`, `%assign`, `%undef`, `EQU`, `%macro`/`%imacro`/`%endmacro` (`%0`, `%1..%N`, `%{N}`, `%%local`), `%rep`/`%endrep`, `%if`/`%ifdef`/`%ifndef`/`%ifidn`/`%ifidni`/`%elif`/`%else`/`%endif`.
- **MASM / ML64 / UASM:** `INCLUDE`, `EQU`, `=`, `TEXTEQU`, `MACRO`/`ENDM` (`LOCAL`), `REPT`/`REPEAT`, `IF`/`IFE`/`IFDEF`/`IFNDEF`/`ELSEIF`/`ELSE`/`ENDIF`, bitwise `NOT`/`SHL`/`SHR`/`AND`/`OR`/`XOR`/`MOD`.
- **MSVC `armasm64`:** `INCLUDE`/`GET`, `EQU`, `SETA`, `MACRO`/`MEND` (`$label`, `$param`, `$param.`), `WHILE`/`WEND`, `IF`/`[`/`ELSE`/`|`/`ENDIF`/`]`, `:DEF:`, `:LAND:`, `:LOR:`, `:LNOT:`, `:NOT:`, `:SHL:`, `:SHR:`.

Safety limits prevent runaway inputs from hanging or exhausting memory: max macro expansion depth `32`, max include depth `16`, max repeat count `16,384`, max step budget `1,000,000`, max output `64 MiB`.

### Static Data Sections
Static data directives across all dialects are translated into real `.aw` `static [mut] sym: [u8 : N] section("...")` declarations:

- **GAS:** `.byte`, `.2byte`/`.short`/`.word`/`.hword`, `.4byte`/`.long`/`.int`, `.8byte`/`.quad`/`.xword`, `.ascii`, `.asciz`/`.string`, `.zero`/`.space`/`.skip`, `.fill`, `.comm`/`.lcomm`, Darwin `.zerofill`.
- **NASM:** `db`, `dw`, `dd`, `dq`, `resb`, `resw`, `resd`, `resq`, `reso`, `times`, `common`.
- **MASM:** `DB`/`BYTE`, `DW`/`WORD`, `DD`/`DWORD`, `DQ`/`QWORD`, `OWORD`/`XMMWORD`, nested `N DUP (V)`, `?`.
- **armasm64:** `DCB`, `DCW`/`DCWU`, `DCD`/`DCDU`, `DCQ`/`DCQU`, `SPACE`/`%`, `FILL`.

Data literals up to `64 KiB` are emitted byte-exact as escaped string literals; zero-only `.bss` allocations and oversized tables emit O(1)-token `{ ..zero }` initializers. External data symbols referenced without a definition emit `static sym: u64 = 0` stubs so translated output always parses and assembles cleanly.

### Instruction Validation & `--strict` Mode
Every translated instruction is validated against `asmwise`'s x86-64 / AArch64 ISA tables (`x86_64_isa.hpp` / `aarch64_isa.hpp`). By default, instructions outside `asmwise`'s current ISA subset (e.g. AVX-512, x87, segment-override TLS loads, GOT relocations) are commented out (`// [asm2aw skipped: ...]`) so large real-world files still assemble end-to-end; pass `--strict` to turn any skipped instruction into a hard error.

---

## Performance & Benchmarking

`asm2aw` is linked independently of `libLLVM-18`, uses trivially copyable IR operands backed by a chunked `StringInterner`, and writes `.aw` directly via `std::to_chars`. On release builds (`clang++ -O3`), typical translation throughput is **1.3–3.5 million LOC/sec** with **5–48 MB peak RSS**.

Run the combined `asmwise` + `asm2aw` benchmark suite (including synthetic NASM, MASM, Darwin Mach-O, `armasm64`, compiler-generated `.s`, and any external repos placed under gitignored `build/bench-corpus/human/`):

```bash
make CXX=clang++ BUILD=release bench
```
