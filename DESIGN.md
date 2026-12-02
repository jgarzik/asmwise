# `asmwise` — Architecture & Design Blueprint

A strongly typed, statically verified, zero-overhead native assembler for **x86-64** and **aarch64**, written in **C++23** (`-fno-exceptions -fno-rtti`, zero third-party dependencies) with a massively table-driven TOML/CSV + Python3 codegen pipeline.

---

## 1. Core Design Decisions

| Area | Decision |
| --- | --- |
| **Targets** | `x86_64`, `aarch64` |
| **Object Formats** | Native **ELF64**, **Mach-O64**, **PE/COFF64** (+ optional `--emit-asm` textual listing) |
| **ABIs** | `sysv64`, `win64`, `aapcs64`, `apple_arm64`, `win_arm64`, plus user-defined `context` |
| **Debug & Unwind** | Default-on **DWARF v5** (`.debug_info`, `.debug_line`, `.eh_frame`), **Win64 SEH** (`.pdata`/`.xdata`), **Mach-O compact unwind** (`__LD,__compact_unwind` / `__TEXT,__eh_frame`) |
| **Syntax** | Clean modern `.aw` syntax only (no legacy NASM compatibility). Destination-first Intel (x86-64) + ARM UAL (aarch64) with brace-delimited constructs |
| **Modules** | Semantic `import "path.aw"` (parsed once, deduplicated, exports `pub` decls); 1 TU -> 1 object file + `-I` search paths |
| **Language Scope (v1)** | Full Phases 1–6 from `notes.md` (registers, types, functions/ABIs, CFG/stack/liveness/clobber/flags/must_check, structured CF, typed calls, pseudo-ops, contexts/handlers, no-spill `auto` regalloc, hygienic typed macros + structured `comptime`, linear ownership, tag refinement, atomic/lock verification) |
| **Safety Model** | Checked by default inside `fn`/`handler`; granular `unchecked(stack, liveness, flags, locks, ownership)` blocks/attributes and `raw_asm` escape hatches |
| **Optimization** | Strict by default (exact programmer instructions + mandatory lowering, branch relaxation, static verification + advisory lints); opt-in `-O1` / `optimize` enables safe peephole, DCE, jump threading, encoding selection, hot/cold layout |
| **Implementation** | C++23 (Clang 18+ & GCC 13+), hand-crafted GNU `Makefile`, zero third-party C++ or Python deps |
| **Data-Driven Tables** | Literal TOML + CSV data files -> Python 3.12 (`tomllib`/`csv`) -> generated `constexpr` C++23 headers |
| **CLI** | `asmwise` binary, `.aw` files, target triples (`x86_64-linux-elf`, `aarch64-macos-macho`, `x86_64-windows-coff`, etc.), `--dump-ast/hir/mir/cfg`, `--emit-asm`, `--check`, `-O1`, `-g0` |

---

## 2. Repository Layout

```text
asmwise/
├── Makefile                    # Auto depfiles, debug/release/asan/ubsan, CC=clang++|g++, codegen rules, test targets
├── README.md
├── DESIGN.md
├── notes.md
├── data/                       # Literal source-of-truth tables (TOML + CSV)
│   ├── arch/
│   │   ├── x86_64_regs.toml    # Register banks, encodings, subregister aliasing bitmasks, classes
│   │   └── aarch64_regs.toml
│   ├── abi/
│   │   ├── sysv64.toml         # Arg/ret regs, callee/caller-saved, stack alignment, red-zone, shadow space
│   │   ├── win64.toml
│   │   ├── aapcs64.toml
│   │   ├── apple_arm64.toml
│   │   └── win_arm64.toml
│   ├── isa/
│   │   ├── x86_64_gpr.csv      # Mnemonic, operand forms, opcode/ModRM/REX/VEX templates, flags/effects/stack
│   │   ├── x86_64_fp.csv
│   │   ├── x86_64_atomic.csv
│   │   ├── x86_64_sys.csv
│   │   ├── x86_64_pseudo.toml  # zero, br.zero, br.eq, save/restore, atomic.add, etc.
│   │   ├── aarch64_dp.csv      # Data-processing imm/reg, 32-bit bitfield packing templates, NZCV effects
│   │   ├── aarch64_ldst.csv
│   │   ├── aarch64_branch.csv
│   │   ├── aarch64_fp.csv
│   │   ├── aarch64_atomic.csv
│   │   └── aarch64_pseudo.toml
│   └── diagnostics.toml        # Diagnostic IDs (E0001..W0001..), severity, message templates, help hints
├── tools/
│   ├── codegen.py              # Main table -> constexpr C++23 generator (invoked by Makefile)
│   ├── gen_isa.py              # Validates & compiles ISA CSV/TOML -> perfect-sorted lookup + encoder tables
│   ├── gen_arch_abi.py         # Generates register/subregister masks & ABI descriptor tables
│   ├── gen_diag.py             # Generates DiagCode enum & constexpr format metadata
│   ├── diff_encode_test.py     # Differential byte-for-byte oracle against llvm-mc / nasm / aarch64-linux-gnu-as
│   └── check_test_coverage.py  # Verifies aggregate tests cover 100% of language features, diag codes, ABIs & formats
├── build/                      # Generated headers (build/gen/*.hpp), objects, binaries (gitignored)
├── src/
│   ├── core/                   # Foundational C++23 utilities
│   │   ├── handles.hpp         # Strong typed Index/Id<Tag> handles, Arena<T, Id>, SmallVec<T, N>
│   │   ├── source.hpp          # SourceManager, FileId, SourceSpan, line/col lookup
│   │   ├── diag.hpp            # DiagEngine, std::expected<T, DiagError>, Rust-style multi-span renderer
│   │   ├── intern.hpp          # Zero-copy StringInterner (SymStr)
│   │   └── bits.hpp            # BitSet<N>, bitfield packers, endian writers, LEB128
│   ├── frontend/
│   │   ├── token.hpp           # Token, TokenKind, constexpr keyword lookup
│   │   ├── lexer.hpp/.cpp      # Zero-copy std::string_view lexer
│   │   ├── ast.hpp             # Flat Arena AST (ExprId, StmtId, DeclId, TypeExprId) + std::variant nodes
│   │   ├── parser.hpp/.cpp     # Recursive-descent + Pratt parser with panic-free error recovery
│   │   └── loader.hpp/.cpp     # Semantic import graph resolver, cycle detection, module cache
│   ├── sema/
│   │   ├── types.hpp/.cpp      # TypeArena: primitives, ptr/addrspace, struct/union/enum/bitstruct, fn, owned<T>, atomic<T>
│   │   ├── hir.hpp             # Typed HIR (resolved names, layouts, contracts, refined types)
│   │   ├── comptime.hpp/.cpp   # Structured comptime evaluator (const, static_assert, comptime if/for, reflection)
│   │   ├── macro_expand.hpp/.cpp # Hygienic typed AST macro expander + clobber/effect propagation
│   │   └── resolver.hpp/.cpp   # Name/scope resolution, struct layout engine, type checking, aggregate validation
│   ├── arch/
│   │   ├── concept.hpp         # C++23 TargetArch concept (regs, flags, inst effects, lowering, encoding)
│   │   ├── x86_64/
│   │   │   ├── arch.hpp        # X86_64 satisfying TargetArch, Register/FlagSet/Operand/Inst types
│   │   │   ├── lower.hpp/.cpp  # HIR -> Mir<X86_64> (frames, structured CF, typed calls, parallel moves, pseudos)
│   │   │   ├── encode.hpp/.cpp # Table-driven REX/VEX/ModRM/SIB/disp/imm encoder + relaxation
│   │   │   └── printer.hpp/.cpp# --emit-asm Intel-syntax printer
│   │   └── aarch64/
│   │       ├── arch.hpp        # AArch64 satisfying TargetArch, X/W/V/D/S regs, NZCV, Operand/Inst types
│   │       ├── lower.hpp/.cpp  # HIR -> Mir<AArch64> (frames, STP/LDP, ADRP+ADD, structured CF, pseudos)
│   │       ├── encode.hpp/.cpp # Table-driven 32-bit orthogonal bitfield encoder + branch relaxation/veneers
│   │       └── printer.hpp/.cpp# --emit-asm ARM UAL printer
│   ├── mir/
│   │   ├── mir.hpp             # MirModule<Arch>, MirFunc<Arch>, BasicBlock, Inst, CfiOp, DataSection
│   │   ├── pass_manager.hpp    # Concepts-based Pipeline<Arch, Passes...> (static dispatch, zero virtuals)
│   │   ├── cfg.hpp             # CFG construction, dominators, loop detection, reachability
│   │   ├── dataflow.hpp        # Generic forward/backward fixpoint lattice solver (used by all verifiers)
│   │   ├── verify_stack.hpp    # Stack depth/alignment, callee-saved preservation, tail-call & unwind CFI emission
│   │   ├── verify_liveness.hpp # Register use-before-init, use-after-clobber, alias collision, context invariants
│   │   ├── verify_flags.hpp    # Per-bit RFLAGS/NZCV def-use tracking for bound flag handles (`-> cmp_flags`)
│   │   ├── verify_results.hpp  # `fails(...) must_check` & `ignore_result` branch-narrowing verifier
│   │   ├── verify_ownership.hpp# Linear `owned<T>` / `consume<T>` leak & use-after-move verifier
│   │   ├── verify_refine.hpp   # Tag/null/range refinement across `match` and conditional branches
│   │   ├── verify_locks.hpp    # `atomic<T>` & `guarded(mutex)` lock-set & lock-order verifier
│   │   ├── regalloc.hpp        # Optional no-spill symbolic allocator (`reg x = auto(...)`) — graph coloring / linear scan
│   │   ├── opt_passes.hpp      # Opt-in (-O1): peephole, DCE, jump threading, encoding shortening, hot/cold layout
│   │   ├── lint_passes.hpp     # Advisory microarch lints (partial reg, redundant REX, suboptimal zero, etc.)
│   │   └── layout.hpp          # Fixpoint section/block layout, branch relaxation, literal pools, final byte emission
│   ├── obj/
│   │   ├── object.hpp          # Target-neutral ObjectFile IR (sections, symbols, relocations, unwind, debug)
│   │   ├── writer_concept.hpp  # ObjectWriter concept
│   │   ├── dwarf.hpp/.cpp      # DWARF v5 (.debug_info, .debug_abbrev, .debug_line, .debug_str, .eh_frame)
│   │   ├── seh.hpp/.cpp        # Win64 / WinARM64 SEH (.pdata, .xdata) unwind code builder
│   │   ├── compact_unwind.hpp/.cpp # Mach-O __LD,__compact_unwind + __TEXT,__eh_frame builder
│   │   ├── elf64.hpp/.cpp      # ELF64 writer (x86_64 & aarch64 relocs)
│   │   ├── macho64.hpp/.cpp    # Mach-O64 writer (x86_64 & arm64 relocs, subsection symbols)
│   │   └── coff64.hpp/.cpp     # PE/COFF64 writer (AMD64 & ARM64 relocs)
│   └── driver/
│       ├── target.hpp          # TargetTriple parser (arch-os-format + default ABI)
│       ├── cli.hpp/.cpp        # Argument parser & driver orchestration
│       └── main.cpp
└── tests/
    ├── test_harness.hpp        # Zero-dep C++23 micro-test framework
    ├── unit/                   # Lexer, parser, types, comptime, macros, encoders, CFG, dataflow, obj writers
    ├── diagnostics/            # Annotated `.aw` files with `// expected-error [E0102]: ...`
    └── e2e/                    # Full `.aw` -> `.o` -> link -> execute tests (x86_64 Linux + structural objdump checks)
```

---

## 3. Hyper-Modern C++23 Idioms

1. **Data-Oriented Arena & Strongly-Typed Handles (`-fno-exceptions -fno-rtti`)**
   - Every IR entity lives in a contiguous `Arena<T, Id<Tag>>` (`std::vector<T>`).
   - `Id<Tag>` wraps a `uint32_t` with `constexpr` sentinel `invalid()` and `operator<=> = default`; impossible to confuse a `TypeId` with a `StmtId` or `BlockId`.
   - Zero heap-per-node allocations, trivial cache locality, and deterministic arena dumps (`--dump-ast`, `--dump-hir`, `--dump-mir`).

2. **Algebraic Sum Types & Visitors**
   - AST/HIR/MIR node payloads use `std::variant<...>` with `template<class... Ts> struct Overloaded : Ts... { using Ts::operator()...; };` and `std::visit`.
   - Error handling uses `std::expected<T, DiagError>` with C++23 monadic `.and_then()` / `.transform()` for clean propagation alongside a non-fatal `DiagEngine` so multiple errors are reported per compile.

3. **Zero-Copy Views & Ranges**
   - Lexer and parser operate purely on `std::string_view` slices into immutable `SourceBuffer` storage (`std::span<const Token>`).
   - Analysis passes and table lookups use `std::span` and `std::ranges` pipelines.

4. **Concept-Constrained Static Polymorphism**
   - `TargetArch`, `MirPass<Arch>`, `DataflowLattice`, and `ObjectWriter` are C++20/23 `concept`s rather than virtual hierarchies:
     ```cpp
     template <typename A>
     concept TargetArch = requires(const typename A::Inst& inst) {
         typename A::PhysReg;
         typename A::RegMask;
         typename A::FlagMask;
         typename A::Inst;
         { A::inst_effects(inst) } -> std::same_as<InstEffects<A>>;
         { A::encode(inst, /*ctx*/) } -> std::same_as<EncodeResult>;
     };
     ```
   - The pass pipeline is composed statically (`run_pipeline<Arch>(mir, passes...)`) with per-pass timing/dump hooks and zero vtable overhead.

5. **Compile-Time Generated `constexpr` Tables**
   - Python3 codegen emits `inline constexpr std::array<...>` sorted tables into `build/gen/*.hpp`.
   - Lookup uses `constexpr` binary search / direct enum indexing; static assertions verify table invariants (sorting, non-overlapping encodings, flag/register mask consistency) at C++ compile time.

---

## 4. Massively Table-Driven Codegen Pipeline

`make` runs `tools/codegen.py` whenever any file under `data/` changes, producing `build/gen/*.hpp` before compiling C++ sources.

### 4.1 ISA Tables (`data/isa/*.csv`)
Each row defines one canonical instruction encoding form **and** its static-analysis semantics in one place so the encoder and verifiers can never drift:
- **Syntax**: `mnemonic`, `op0..op3` operand classes (`r64`, `r32`, `rm64`, `imm8s`, `imm32`, `rel32`, `mem`, `xn`, `wn`, `imm12`, `simm19`, etc.)
- **Encoding**:
  - x86-64: mandatory prefixes (`66`/`F2`/`F3`), REX.W/R/X/B rules, opcode bytes, ModRM `/digit` or `/r`, VEX/EVEX map, imm/disp widths
  - aarch64: 32-bit base opcode word + named bitfield slots (`Rd@0:5`, `Rn@5:5`, `Rm@16:5`, `imm12@10:12`, `sh@22:1`, etc.) + immediate constraint predicate (`logical_imm64`, `scaled_uimm12`, etc.)
- **Semantics (feeds all MIR verifiers!)**:
  - `explicit_rw`: operand read/write/readwrite modes (`W,R`, `RW,R`, `R,R`)
  - `implicit_reads`, `implicit_writes`, `implicit_clobbers` (e.g. `mul` -> `rax,rdx`; `syscall` -> `rcx,r11`; `bl` -> `x30`)
  - `flags_read`, `flags_write`, `flags_undef` (exact per-bit `CF|ZF|SF|OF|PF|AF` or `N|Z|C|V`)
  - `stack_delta` (`-8`, `+8`, `0`, `dynamic`)
  - `flow` (`fallthrough`, `branch_cond`, `branch_uncond`, `call`, `ret`, `trap`, `indirect_jump`)
  - `mem_order` (`none`, `acquire`, `release`, `acq_rel`, `seq_cst`)
  - `lint_tags` (`partial_reg_write`, `slow_flag_merge`, `macro_fusible`, etc.)

### 4.2 Register & Subregister Tables (`data/arch/*_regs.toml`)
Defines every physical register with its hardware encoding ID, bank (`gpr`, `fp`, `vec`, `sys`), bit width, and a **subregister bitmask** (`u64` / `BitSet`) representing the exact architectural storage units covered.
- On x86-64: `rax` covers bytes `0..7`, `eax` covers `0..3` (with `zero_extends_parent = true`), `ax` covers `0..1`, `ah` covers `1`, `al` covers `0`.
- On aarch64: `x0` covers bytes `0..7`, `w0` covers `0..3` (`zero_extends_parent = true`), `q0`/`d0`/`s0`/`h0`/`b0` alias cleanly.
- Alias collision detection and liveness kill-sets fall straight out of bitwise `&` / `|` on generated `constexpr` masks.

### 4.3 ABI & Calling Convention Tables (`data/abi/*.toml`)
Declares for `sysv64`, `win64`, `aapcs64`, `apple_arm64`, `win_arm64`:
- Integer & FP argument register sequences and return registers
- Callee-saved vs caller-saved vs reserved (`rsp`/`sp`, `x18` on Apple/WinARM64, `x29`/`rbp` frame pointer)
- Stack alignment at call sites (`16`), red zone (`128` on SysV/Apple ARM64, `0` on Win64), home/shadow space (`32` on Win64)
- Default prologue/epilogue recipes and unwind register numbering (DWARF regnums, SEH regnums, compact unwind encodings).

### 4.4 Diagnostics Table (`data/diagnostics.toml`)
Maps every diagnostic code (`E0001`..`E9999`, `W0001`..) to severity, category, message format string, and optional fix-it hint.

---

## 5. Language Specification Summary (Phases 1–6)

1. **Modules & Top-Level Items**
   - `import "path.aw"` (semantic, deduplicated; exports `pub` items)
   - `const NAME: T = <comptime_expr>` / `static_assert <comptime_expr> [, "msg"]`
   - `struct`, `union`, `enum`, `bitstruct` with `layout(c | packed | explicit)`, explicit `@ offset`, `align(N)`, embedded bases, flexible arrays `T[]`, `atomic<T>`, `guarded(lock_field) { ... }`
   - `static [mut] name: T = { field: val, ..zero }` & indexed dispatch tables `[T; N] = { IDX: val, ..default }`
   - `extern fn`, `pub fn`, `fn`, `context`, `handler ... in Ctx`
   - `macro name<...>(...) clobbers(...) { ... }`
2. **Typed Registers & Stack Locals**
   - `reg name[: Type] = phys_reg` | `reg name[: Type] = auto[(callee_saved | caller_saved | exclude: ...)]`
   - Subregister projection (`count.u32`, `count.u8`) and lexical `scope { ... }`
   - `local name: Type [align(N)]` inside `frame(auto)` functions
3. **Instructions, Typed Memory & Flags**
   - Native x86-64 (Intel) and aarch64 (UAL) mnemonics; `[obj.field]` resolves offset & verifies operand bit-width against field type
   - Flag capture & checked consumption: `cmp a, b -> f` / `subs x0, x1, x2 -> f` followed by `je f, .lbl` / `b.eq f, .lbl` / `cmovl f, dst, src`
   - Pseudo-ops from `*_pseudo.toml`: `zero`, `zero.noflags`, `br.zero`, `br.eq`, `add.checked`, `save`/`restore`, `atomic.add`, etc.
4. **Functions, Calls, Error Contracts & Control Flow**
   - `abi(...)`, `frame(auto | none | manual)`, `fails(pred) [must_check]`, `clobbers(...)`, `unchecked(...)`
   - Typed `call f(a, b) [-> res] [else .err]` (resolves parallel register moves safely using cycle-breaking without clobbering live regs; raw `call f` remains legal) and `ignore_result call f(...)`
   - Structured `if cond [likely|unlikely] { ... } else { ... }`, `while cond { ... }`, `loop { ... }`, `break`/`continue`, `match val.tag { TAG => { ... } else => { ... } }` with predictable, documented lowering
   - `comptime if`, `comptime for f in fields(T) { ... }`
5. **Ownership, Refinement & Concurrency**
   - Linear `owned<T>` return types and `consume<T>` parameter contracts (must be consumed, returned, or transferred on every path; no use-after-move)
   - Refinement facts propagated along CFG edges (`!= null`, `tag == TAG_PTR`, signed/unsigned comparisons)
   - `atomic<T>` enforces atomic instructions/pseudo-ops; `guarded(mutex)` fields require lock held in the lock-set state established by functions annotated `acquires(lock)` / `releases(lock)` / `requires_lock(lock)`

---

## 6. Compilation & Verification Pipeline

```text
Source (.aw) + Imports
   │  [1] Lexer + Pratt/RD Parser (zero-copy)
   ▼
Flat Arena AST
   │  [2] Semantic Import Loader + Comptime Evaluator + Hygienic Macro Expander
   │  [3] Type / Layout / Scope Resolver + Aggregate Initializer Validator
   ▼
Typed HIR
   │  [4] Arch Lowering: HIR -> Mir<Arch>
   │      (auto stack frames, structured CF, typed calls / parallel moves, pseudo-ops, CFI ops)
   ▼
Mir<Arch>  (all passes below are template<TargetArch Arch>, static dispatch)
   │  [5] CFG Builder + Dominators + Reachability
   │  [6] Optional No-Spill Register Allocator (`reg x = auto(...)`, fails on spill)
   │  [7] Static Verification Suite (all powered by shared DataflowLattice<Arch>):
   │        - Stack depth, call alignment, callee-saved preservation, tail-call validity
   │        - Register liveness, use-before-init, use-after-clobber, alias collision, context contracts
   │        - Per-bit CPU flag def-use verification (RFLAGS / NZCV)
   │        - Mandatory error-return (`fails(...) must_check`) verification
   │        - Linear resource ownership (`owned<T>` / `consume<T>`) verification
   │        - Tag & nullability refinement verification
   │        - Concurrency (`atomic<T>` & `guarded(mutex)` lock-set) verification
   │  [8] Advisory Microarch Lints (warnings only)
   │  [9] Opt-in Optimizer (-O1 / optimize): peephole, DCE, jump threading, encoding shortening, hot/cold layout
   │ [10] Section Layout & Fixpoint Branch Relaxation (x86 disp8/disp32; aarch64 branch veneers / literal pools)
   │ [11] Table-Driven Binary Instruction Encoder (+ optional --emit-asm)
   ▼
ObjectFile IR (sections, bytes, symbols, relocs, source spans, frame/CFI info, types)
   │ [12] Debug & Unwind Builders:
   │        - DWARF v5 (.debug_info, .debug_line, .eh_frame)
   │        - Win64 / WinARM64 SEH (.pdata, .xdata)
   │        - Mach-O compact unwind + __eh_frame
   │ [13] Native ObjectWriter<Format>: ELF64 | Mach-O64 | PE/COFF64
   ▼
Native Object File (.o / .obj)
```

---

## 7. Verification & Testing Strategy

1. **Zero-dep C++23 Unit Suite (`make test-unit`)**: lexer, parser, error recovery, type layouts, `comptime`, macros, CFG/dominators, every dataflow verifier, regalloc, opt-in passes, and binary structure assertions for ELF64/Mach-O64/COFF64 + DWARF/SEH/compact-unwind.
2. **Differential Encoding Oracle (`make test-diff`)**: `tools/diff_encode_test.py` assembles comprehensive instruction/addressing/immediate matrices with `asmwise` and compares emitted machine bytes byte-for-byte against `llvm-mc`, `nasm` (x86-64), and `aarch64-linux-gnu-as` (aarch64).
3. **Diagnostic Negative Suite (`make test-diag`)**: `.aw` fixtures with inline `// expected-error [E....]: ...` assertions proving every Phase 1–6 static check catches its exact bug class and span, and that `unchecked(...)` scopes suppress only the named check.
4. **End-to-End Execution & Structural Tests (`make test-e2e`)**:
   - Assemble `.aw` -> ELF64 `.o` -> link with system `ld`/`gcc` (including C interop) -> execute and verify return codes/stdout + `readelf --debug-dump=info,decodedline,frames` on x86-64 Linux.
   - Assemble aarch64 ELF64 `.o` -> verify with `aarch64-linux-gnu-ld` & `aarch64-linux-gnu-objdump` / `readelf`.
   - Assemble Mach-O64 and PE/COFF64 `.o` -> verify headers, sections, relocations, SEH `.pdata`/`.xdata`, Mach-O compact unwind, and DWARF sections via `llvm-objdump` / `llvm-readobj` / custom parsers.
5. **Aggregate Feature-Coverage Enforcement (`make test-coverage`)**:
   - Maintain a declarative feature-coverage manifest (`tests/feature_matrix.toml`) enumerating every language construct (Phases 1–6), every diagnostic code in `data/diagnostics.toml`, every ABI in `data/abi/`, every object format, every unwind/debug format, and every ISA instruction family.
   - `tools/check_test_coverage.py` verifies during `make test` that the aggregate test suite (unit + diag + diff + e2e) exercises every single entry — failing tests if a feature or diagnostic code lacks coverage.

---

## 8. Implementation Milestones

| Milestone | Scope | Exit Gate |
| --- | --- | --- |
| **M0: Foundation & Codegen** | `Makefile`, `core/` (arenas, handles, spans, Rust-style diagnostics, bits), TOML/CSV schemas + `tools/codegen.py` generating `constexpr` arch/ABI/ISA/diag tables, `TargetArch` concept | `make` builds cleanly on both `clang++` and `g++` with `-std=c++23 -fno-exceptions -fno-rtti -Wall -Wextra -Werror`; table static_asserts & unit tests pass |
| **M1: Frontend & Semantic Core** | Zero-copy lexer, recursive-descent + Pratt parser, AST arena, semantic `import` loader, type system (`struct`/`union`/`enum`/`bitstruct`/`ptr`/`atomic`/`owned`), `comptime` evaluator, hygienic typed macros, `--dump-ast/hir` | Parses & type-checks all Phase 1–6 constructs; comptime/macro/layout unit + diagnostic tests pass |
| **M2: Table-Driven Encoders & Native Objects** | `Mir<Arch>`, x86-64 & aarch64 table-driven encoders + branch relaxation + `--emit-asm`, ELF64 / Mach-O64 / PE/COFF64 writers + DWARF v5 + Win64 SEH + Mach-O compact unwind | Differential encoder oracle matches `llvm-mc`/`nasm`/`aarch64-linux-gnu-as` byte-for-byte; Linux x86-64 link-and-run e2e + `readelf`/`llvm-readobj` checks pass for all 3 formats |
| **M3: Lowering & Core Static Verification (Phases 1–4)** | Auto stack frames, structured CF, typed calls (parallel moves), pseudo-ops, CFG/dominators, generic dataflow engine, stack/alignment/callee-saved verifier, liveness/clobber/alias verifier, per-bit flag tracker, `must_check` verifier, granular `unchecked(...)` | All Phase 1–4 positive e2e & negative diagnostic suites pass on both x86-64 and aarch64 |
| **M4: Contexts, RegAlloc, Ownership, Refinement, Locks & Opt-In Optimizer (Phases 5–6)** | `context`/`handler` verification, no-spill `auto` register allocator, linear `owned`/`consume` verifier, tag/null refinement pass, `atomic`/`guarded(mutex)` lock-set verifier, advisory microarch lints, `-O1` opt-in optimizer (peephole, DCE, jump threading, encoding shortening, hot/cold layout) | Full Phase 1–6 test matrix passes across x86-64 & aarch64 and all 3 object formats, including realistic multi-module interpreter/runtime benchmark programs |
