# The `asmwise` Language Specification

**Version:** 1.0.0  
**Status:** Draft. Describes the language and the checks as implemented in `asmwise` 0.5. CI verifies that the generated tables, rule IDs and test mappings stay in sync with the code; it does not prove that the checks are complete. Known gaps are listed in [`docs/LIMITATIONS.md`](../docs/LIMITATIONS.md).  
**Companion Machine-Readable Artifacts:**
- Lexical & operator table: [`spec/lexical.toml`](lexical.toml) → codegen `build/gen/token_table.hpp`
- Formal concrete grammar: [`spec/grammar.peg`](grammar.peg) → verified by `tools/check_grammar.py`
- Conformance traceability matrix: [`spec/conformance.toml`](conformance.toml) → verified by `tools/check_spec.py`
- Architecture, ABI, ISA & diagnostic tables: `data/{arch,abi,isa,diagnostics.toml}` → codegen `build/gen/*.hpp`

---

## 0. Conventions and Rule Traceability

Every normative requirement in this specification is anchored by a unique rule identifier of the form `r[aw.<domain>.<name>]`.

- Every diagnostic in `data/diagnostics.toml` (`E0xxx` / `W0xxx`) MUST link to an anchor in this document.
- Every anchor `r[aw.*]` MUST be mapped in `spec/conformance.toml` to executable tests in `tests/`.
- All tables bounded by `<!-- BEGIN GENERATED: ... -->` markers are mechanically synchronized from `spec/lexical.toml` and `data/` by `tools/check_spec.py --check` in CI.
- Unless a construct is explicitly wrapped in `unchecked(...)` or `raw_asm { ... }`, all static verification passes defined in Section 9 are mandatory.
- Section 9 states what each check models. A program that passes every check can still be wrong: each check covers the situations it describes and no more. Where the implementation is known to be weaker than a rule, the section says so and [`docs/LIMITATIONS.md`](../docs/LIMITATIONS.md) has the details.

---

## 1. Lexical Structure

The authoritative lexical definition lives in `spec/lexical.toml`.

r[aw.lex.chars]
Source files are UTF-8 encoded text (`.aw`). Any byte outside recognized whitespace, comments, identifiers, literals, or operators produces diagnostic `E0001`.

r[aw.lex.comments_ws]
Horizontal whitespace (`' '`, `'\t'`, `'\r'`) and block comments (`/* ... */`) separate tokens without terminating statements. Line comments begin with `;` or `//` and extend to the next `\n`. Newlines (`\n`) terminate line-oriented statements (`InstStmt`, `CallStmt`, `RegDeclStmt`, `LocalDeclStmt`).

r[aw.lex.literals]
- **Integer literals** accept decimal (`[0-9][0-9_]*`), hexadecimal (`0x`/`0X`), binary (`0b`/`0B`), and octal (`0o`/`0O`) forms with optional `_` separators. A base prefix without digits emits `E0003`.
- **Float literals** accept decimal digits with fractional `.digits` and optional exponent `[eE][+-]?digits`.
- **String literals** (`"..."`) and **character literals** (`'...'`) support escapes `\n`, `\r`, `\t`, `\0`, `\\`, `\"`, `\'`, and `\xHH`. Unterminated strings, characters, or block comments emit `E0002`.
- **Identifiers** match `[A-Za-z_][A-Za-z0-9_]*`. Local labels (`DotIdent`) match `.[A-Za-z_][A-Za-z0-9_]*` when `.` is not immediately preceded by an adjacent identifier token.

r[aw.lex.keywords_ops]
Reserved keywords and operators are defined exclusively in `spec/lexical.toml` and generated into `build/gen/token_table.hpp`.

### 1.1 Reserved Keywords (Generated from `spec/lexical.toml`)

<!-- BEGIN GENERATED: keywords -->
| Group | Reserved Keywords |
|---|---|
| `attr` | `abi`, `acquires`, `align`, `clobbers`, `fails`, `frame`, `guarded`, `layout`, `must_check`, `optimize`, `releases`, `requires_lock`, `section`, `unchecked` |
| `comptime` | `alignof`, `comptime`, `fields`, `for`, `offsetof`, `sizeof` |
| `context` | `context`, `exit`, `handler`, `input`, `pinned`, `scratch` |
| `decl` | `bitstruct`, `const`, `enum`, `extern`, `fn`, `import`, `macro`, `mut`, `pub`, `static`, `static_assert`, `struct`, `union` |
| `hint` | `likely`, `unlikely` |
| `literal` | `false`, `null`, `true` |
| `stmt` | `auto`, `break`, `call`, `continue`, `else`, `if`, `ignore_result`, `in`, `local`, `loop`, `match`, `raw_asm`, `reg`, `return`, `scope`, `while` |
<!-- END GENERATED: keywords -->

### 1.2 Binary Operator Precedence (Generated from `spec/lexical.toml`)

<!-- BEGIN GENERATED: precedence -->
| Precedence | Associativity | Operators |
|---:|---|---|
| 10 | Left | `*`, `/`, `%` |
| 9 | Left | `+`, `-` |
| 8 | Left | `<<`, `>>` |
| 7 | Left | `<`, `<=`, `>`, `>=`, `<s`, `<=s`, `>s`, `>=s`, `<u`, `<=u`, `>u`, `>=u` |
| 6 | Left | `==`, `!=` |
| 5 | Left | `&` |
| 4 | Left | `^` |
| 3 | Left | `|` |
| 2 | Left | `&&` |
| 1 | Left | `||` |
<!-- END GENERATED: precedence -->

---

## 2. Concrete Grammar

The formal concrete syntax is defined by the executable Parsing Expression Grammar in `spec/grammar.peg`.

r[aw.syntax.grammar]
A conforming `asmwise` translation unit MUST match the start production `File` in `spec/grammar.peg`. Unexpected tokens emit `E0010`; top-level parser recovery guarantees forward progress on malformed input.

r[aw.syntax.ident]
Declaration names, field names, register alias names, and label targets require valid identifiers (`E0011` otherwise).

r[aw.syntax.type_expr]
Type expressions match `TypeExpr`: prefix arrays `[T : N]` / `[T, N]`, suffix arrays `T[N]` / `T[]`, function pointers `fn(T1, ...) -> R abi(...)`, generic types (`ptr<T>`, `nonnull<T>`, `owned<T>`, `consume<T>`, `atomic<T>`, `bits<N>`, `handler<Ctx>`), and named scalar or user types (`E0012` on malformed type).

r[aw.syntax.expr_prec]
Expressions parse via left-associative Pratt precedence climbing across levels 1 (`||`) through 10 (`*`, `/`, `%`), unary prefix (`-`, `~`, `!`, `&`), and postfix field access `.field` (`E0013` on malformed expression). Explicit signed (`<s`, `<=s`, `>s`, `>=s`) and unsigned (`<u`, `<=u`, `>u`, `>=u`) comparison operators are first-class tokens.

r[aw.syntax.operand]
Instruction operands match `Operand`: memory operands (with optional x86-64 width hints `byte`/`word`/`dword`/`qword` or AArch64 `[base, #off]`, `[base, #off]!`, `[base], #off`), local labels (`.lbl`), AArch64 shifts (`lsl #N`), explicit immediates (`#expr`), subregister projections (`alias.u32`), or general expressions (`E0014` on malformed operand).

r[aw.syntax.attributes]
Declaration attributes (`layout(...)`, `align(...)`, `abi(...)`, `frame(...)`, `fails(...)`, `must_check`, `optimize`, `clobbers(...)`, `unchecked(...)`, `acquires(...)`, `releases(...)`, `requires_lock(...)`, `section(...)`) MUST use recognized mode keywords (`E0015` on unknown modifier).

---

## 3. Modules and Imports

r[aw.mod.import_resolve]
`import "path"` resolves `path` relative to the importing file's directory first, then each `-I` search directory, using non-throwing filesystem queries. A missing file emits `E0100`. Imports are semantic (AST-level), deduplicated by canonical path, and expose exported declarations without textual preprocessor inclusion.

r[aw.mod.acyclic]
The module import graph MUST be a directed acyclic graph (DAG). Any cycle detected on the active load stack emits `E0101`.

---

## 4. Compile-Time Evaluation and Reflection

r[aw.comptime.eval]
Constant declarations (`const`), array lengths, explicit field offsets, alignment arguments, `bitstruct` widths/offsets, `static_assert` predicates, `comptime if` conditions, and static initializers MUST evaluate to compile-time constants (`E0110` otherwise). Integer negation, addition, subtraction, and multiplication use two's-complement 64-bit wrapping arithmetic; shift counts MUST lie in `0..63`.

r[aw.comptime.static_assert]
`static_assert <cond> [, "<msg>"]` evaluates `<cond>` at compile time (both at module scope and inside function bodies). A false result emits `E0111` with the optional message.

r[aw.comptime.div_zero]
Division (`/`) or remainder (`%`) by zero, or `INT64_MIN / -1` / `INT64_MIN % -1`, in a compile-time expression emits `E0112`.

r[aw.comptime.reflection]
Built-in compile-time reflection primitives evaluate target-aware metadata:
- `sizeof(T)`, `alignof(T)`, `offsetof(T, field)` return exact byte counts/offsets.
- `fields(T)` yields the ordered field descriptors of struct `T` for `comptime for f in fields(T) { ... }`, materializing `f.offset` and `f.size` per iteration.
- Target booleans `is_x86_64`, `is_aarch64`, `is_linux`, `is_macos`, `is_windows` control `comptime if` blocks at both module scope and statement scope.

---

## 5. Hygienic Semantic Macros

r[aw.macro.arity_lookup]
Macro invocations `name a, b` or `name(a, b)` resolve against declared `macro` definitions in scope. Passing the wrong argument count emits `E0120`.

r[aw.macro.recursion_limit]
Macro expansion depth is bounded (maximum depth 32). Exceeding the recursion limit emits `E0121`.

r[aw.macro.typed_params]
Macro parameters carry syntactic kinds (`reg`/`register`, `writable_operand`, `operand`, `imm`, `label`, `type`). Passing an argument whose operand category violates the declared parameter kind emits `E0122`.

r[aw.macro.hygiene_clobbers]
Every local `.label` defined inside a macro body is hygienically alpha-renamed (`__m<id>_<name>`) per expansion so repeated invocations cannot collide. Any `clobbers(...)` annotation on a `macro` propagates directly to MIR instruction effects for liveness and flag verification.

---

## 6. Type System, Data Layout, and Static Initializers

Primitive scalar types are `void`, `bool`, `u8`, `u16`, `u32`, `u64`, `i8`, `i16`, `i32`, `i64`, `f32`, `f64`, `usize`, `isize` (64-bit on all supported targets). Pointer and qualifier wrappers (`ptr<T>`, `nonnull<T>`, `owned<T>`, `consume<T>`, `fn(...) -> R`, `handler<Ctx>`) are 8 bytes, 8-byte aligned.

r[aw.type.resolve]
Every referenced type, struct, enum, bitstruct, constant, or symbol MUST resolve in lexical or imported scope (`E0200` otherwise).

r[aw.type.unique_decl]
Duplicate type, field, constant, static, function, context, or macro declarations in the same scope emit `E0201`.

r[aw.type.struct_layout]
- `layout(c)` (default) aligns each field to `alignof(field_type)` and pads struct size to a multiple of struct alignment.
- `layout(packed)` sets field alignment to 1 byte with no trailing padding.
- `layout(explicit)` requires every field to specify `@ offset` with non-negative, non-overlapping byte intervals (`E0202` on missing offset, negative offset, or overlap).
- `align(N)` requires `N` to be a positive power of two (`E0202` otherwise).
- `union` places all fields at offset `0` with size equal to the aligned maximum field size.

r[aw.type.field_lookup]
Field projections `[reg.field]`, nested `[reg.a.b]`, `offsetof(T, field)`, and bitstruct metadata (`BS.field.mask`, `.shift`, `.width`) require the base type to be a struct/bitstruct containing the named field (`E0203` otherwise).

r[aw.type.mem_width]
When a typed memory operand `[reg.field]` is paired with a general-purpose register operand on a move or ALU instruction (excluding `lea` and zero/sign-extending loads `movzx`/`movsx`/`movsxd`/`ldrb`/`ldrh`/`ldrsb`/`ldrsh`/`ldrsw`), the register bit-width MUST equal `sizeof(field) * 8` (`E0204` on mismatch).

r[aw.type.static_init]
`static` defaults to `.rodata`, `static mut` to `.data`, and `section("...")` selects a custom or `.bss` section. Struct initializers `{ f: v, ... }` MUST initialize every field unless `..zero` or `..default` is present; duplicate or unknown fields emit `E0205`. Indexed array initializers `{ idx: &sym, ..zero }` emit exact symbol relocations. String literal initializers unescape `\n`, `\r`, `\t`, `\0`, `\\`, `\"`, `\'`, `\xHH`.

r[aw.type.bitstruct]
A `bitstruct Name : BackingInt` MUST have a 1–8 byte backing integer (`total_bits <= 64`). Every `field: bits<W> @ O` MUST satisfy `W >= 1`, `O >= 0`, `O + W <= total_bits`, and pairwise disjoint bit masks (`E0206` otherwise). Each field exposes compile-time constants `Name.field.width = W`, `Name.field.shift = O`, and `Name.field.mask = ((1 << W) - 1) << O`.

r[aw.type.compat]
Pointer, handler, and function-pointer type annotations MUST match compatible referent and signature types (`E0207` on incompatibility).

---

## 7. Registers, Scoping, and No-Spill Allocation

r[aw.reg.phys_lookup]
Physical register names in `reg alias = phys`, `@ reg` parameter/return bindings, `clobbers(...)`, and instruction operands MUST exist in the active target architecture table (`data/arch/<arch>_regs.toml`; `E0300` otherwise).

r[aw.reg.alias_disjoint]
Register aliases declared via `reg name[: Type] = phys` are lexically scoped (`scope { ... }`, `if`, `while`, `loop`). Two live aliases in overlapping scopes MUST NOT alias overlapping hardware register units (e.g., `rbx` and `ebx`, or `x0` and `w0`), verified via `UnitMask` intersection (`E0301`).

r[aw.reg.subreg_proj]
Subregister projections `alias.u64`, `.u32`, `.u16`, `.u8`, `.i64`, `.i32`, `.i16`, `.i8` resolve to the corresponding architectural subregister of `alias` (`E0302` if no such subregister exists).

r[aw.reg.nospill_alloc]
`reg v[: Type] = auto([caller_saved | callee_saved] [, exclude: r1, ...])` allocates a concrete 64-bit physical GPR without ever introducing implicit stack spills. The allocator computes backward CFG physical-register liveness across blocks and extends intervals over loop back-edges; if no non-interfering candidate exists (accounting for call crossings and `exclude:` masks), compilation fails deterministically with `E0303`.

---

## 8. Functions, ABIs, Calls, Structured Control Flow, and Pseudo-Ops

r[aw.abi.contract]
Every function `fn` has a target-compatible calling convention `abi(...)` (defaulting to the target OS ABI). Requesting an ABI incompatible with the target architecture emits `E0400`.

### 8.1 Supported ABIs (Generated from `data/abi/*.toml`)

<!-- BEGIN GENERATED: abis -->
| ABI | Arch | Int Args | Int Ret | Stack Align | Shadow Space | Red Zone |
|---|---|---|---|---:|---:|---:|
| `aapcs64` | `aarch64` | `x0, x1, x2, x3, x4, x5, x6, x7` | `x0, x1` | 16 | 0 | 0 |
| `apple_arm64` | `aarch64` | `x0, x1, x2, x3, x4, x5, x6, x7` | `x0, x1` | 16 | 0 | 128 |
| `sysv64` | `x86_64` | `rdi, rsi, rdx, rcx, r8, r9` | `rax, rdx` | 16 | 0 | 128 |
| `win64` | `x86_64` | `rcx, rdx, r8, r9` | `rax` | 16 | 32 | 0 |
| `win_arm64` | `aarch64` | `x0, x1, x2, x3, x4, x5, x6, x7` | `x0, x1` | 16 | 0 | 0 |
<!-- END GENERATED: abis -->

r[aw.abi.parallel_call]
Typed calls `call callee(a0, a1, ...) [-> dst] [else .err]` assign all arguments simultaneously according to the callee's ABI/explicit `@ reg` signature:
1. Moves whose destination register unit is not read by any remaining pending source (including `MemOp` base/index registers) are emitted first in topological order.
2. Pure register 2-cycles on x86-64 with no external readers emit a single `xchg`.
3. General $k$-cycles are broken via ABI caller-saved scratch (`r11` on x86-64, `x16` on AArch64) with source rewriting.
4. `else .err` emits the failure test corresponding to the callee's `fails(...)` predicate (`eq0`, `lt0`, `eq_neg1`, or `carry`) on both x86-64 and AArch64.

r[aw.cf.structured]
Structured control-flow statements (`if cond [likely|unlikely] { ... } [else ...]`, `while cond { ... }`, `loop { ... }`, `break`, `continue`, `match expr { pat => .lbl | { ... }, else => ... }`) lower directly to zero-overhead compare/branch machine instructions with no hidden runtime or temporaries. `if cond unlikely` marks the `then` block cold; `if cond likely` marks the `else` block cold.

r[aw.cf.pseudo_sugar]
Table-driven semantic pseudo-instructions (`zero`, `zero.noflags`, `br.zero`, `br.nonzero`, `br.eq`, `br.ne`, `add.checked`, `save`, `restore`, `swap`, `atomic.add`, `atomic.sub`, `atomic.load`, `atomic.store`) and algebraic assignment sugar (`=`, `+=`, `-=`, `&=`, `|=`, `^=`) expand deterministically 1-to-1 per target architecture without allocating hidden temporaries.

### 8.2 Semantic Pseudo-Instructions (Generated from `data/isa/*_pseudo.toml`)

<!-- BEGIN GENERATED: pseudos -->
| Pseudo-Op | Arity | x86-64 Lowering | AArch64 Lowering |
|---|---:|---|---|
| `add.checked` | 3 | `add_jo` | `adds_bvs` |
| `atomic.add` | 2 | `lock_add` | `ldaddal` |
| `atomic.load` | 2 | `atomic_load` | `ldar` |
| `atomic.store` | 2 | `atomic_store` | `stlr` |
| `atomic.sub` | 2 | `lock_sub` | — |
| `br.eq` | 3 | `cmp_je` | `cmp_beq` |
| `br.ne` | 3 | `cmp_jne` | `cmp_bne` |
| `br.nonzero` | 2 | `test_jnz` | `cbnz` |
| `br.zero` | 2 | `test_jz` | `cbz` |
| `restore` | variadic | `pop_list_rev` | `ldp_list_rev` |
| `save` | variadic | `push_list` | `stp_list` |
| `swap` | 2 | `xchg_pair` | — |
| `zero` | 1 | `xor_self32` | `mov_xzr` |
| `zero.noflags` | 1 | `mov_zero32` | `mov_xzr` |
<!-- END GENERATED: pseudos -->

---

## 9. Formal Static Verification Semantics (Phases 1–6)

All verifiers check one function at a time, trusting `extern fn` contracts as declared, and operate over the function's explicit Control-Flow Graph $G = (B, E, b_{\text{entry}})$ via monotonic forward dataflow to fixpoint:

$$\text{In}[b] = \bigsqcup_{p \in \text{pred}(b)} \text{Out}[p], \qquad \text{Out}[b] = \llbracket b \rrbracket(\text{In}[b])$$

Diagnostics are emitted only for reachable blocks $b \in \text{Reach}(G, b_{\text{entry}})$.

### 9.1 Stack Discipline & ABI Preservation (`StackVerifyPass`)

The stack verifier tracks *values*, not register names. Let $\text{CS}(\text{abi}) = \langle c_1, \dots, c_n \rangle$ be the ABI's callee-saved registers (excluding SP) and let the abstract value domain be $V = \{\top\} \cup \{\text{entry}(c_k)\}$, where $\text{entry}(c_k)$ is "the value $c_k$ held on function entry" and $\top$ is unknown.

State domain: $S = (\text{depth} \in \mathbb{Z},\ \text{conflict} \in \mathbb{B},\ \text{dynamic} \in \mathbb{B},\ \text{fp} \in \mathbb{Z} \cup \{\top\},\ \text{reg}: \text{Reg} \to V,\ \text{slot}: \mathbb{Z} \rightharpoonup V)$.

- $\text{depth}$ is the net SP delta from entry; $\text{fp}$ is the frame pointer's offset from entry SP when it was set from SP (`mov rbp, rsp`, `mov x29, sp`, `lea rbp, [rsp + k]`, `add x29, sp, #k`).
- $\text{reg}$ covers every GPR and vector register; $\text{slot}$ maps 8-byte stack slots at known offsets from entry SP to the value stored there.
- Entry: $\text{depth} = 0$, $\text{fp} = \top$, $\text{reg}(c_k) = \text{entry}(c_k)$, all other registers $\top$, no slots.
- Join: $\text{conflict}' = \text{conflict}_1 \lor \text{conflict}_2 \lor (\neg \text{dyn} \land d_1 \neq d_2)$, $\text{dynamic}' = \text{dyn}_1 \lor \text{dyn}_2$; $\text{fp}$, $\text{reg}$ and $\text{slot}$ keep a value only where both paths agree (otherwise $\top$ / dropped).

Transfer (value-carrying registers are 64-bit GPRs and, on AArch64, the 64-bit `dN` views, since AAPCS64 only preserves the low 64 bits of v8–v15):
- `push r` stores $\text{reg}(r)$ to $\text{slot}(\text{depth} - 8)$; `pop r` loads $\text{reg}(r) \leftarrow \text{slot}(\text{depth})$. `stp`/`str`/`stur` and `ldp`/`ldr`/`ldur` with SP- or FP-relative addresses (including pre/post-index writeback) store and load the corresponding slots; `mov r64, [m]` / `mov [m], r64` do the same on x86-64.
- `mov`/`fmov` between value-carrying registers copies the value; `xchg` swaps.
- Any other write or clobber of a register (including the caller-saved set at a `call`) sets it to $\top$. Any other write to stack memory at a known address drops the overlapping slots.
- Slots below $\text{depth} - \text{abi.red\_zone}$ are dropped (released stack is not preserved); at a `call`, slots below SP and the callee's shadow space are dropped.
- `mov rsp, rbp`, `lea rsp, [rbp + k]`, `leave`, `mov sp, x29` and `add|sub sp, x29, #k` recover a known $\text{depth}$ from $\text{fp}$. `sub`/`and` of SP by an amount unknown statically sets $\text{dynamic}$; any other unrecognized SP write also discards all slots.

A function **exit** is a `FlowKind::Ret` instruction or a direct jump (conditional or not) to a label that is not a block of the current function (a tail call).

r[aw.stack.merge_depth]
At every reachable CFG merge block where $\text{dynamic} = \text{false}$, all incoming paths MUST agree on net stack pointer delta (`E0401` if $\text{conflict} = \text{true}$).

r[aw.stack.call_align]
Immediately before any `FlowKind::Call` instruction (when $\neg\text{dynamic} \land \neg\text{conflict}$), $(\text{entry\_misalign} - \text{depth}) \bmod \text{abi.stack\_align} = 0$ MUST hold (`E0402` otherwise).

r[aw.stack.callee_saved]
At every exit of a non-handler function, $\text{reg}(c_k) = \text{entry}(c_k)$ MUST hold for every $c_k \in \text{CS}(\text{abi})$ (`E0403` otherwise). The diagnostic names each offending register and, when known, whose entry value it holds instead (e.g. restoring `push rbx; push r12` with `pop rbx; pop r12` reports that `rbx` holds the entry value of `r12`). Saving a register somewhere the verifier cannot track (see *Limits* below) is conservatively rejected.

r[aw.stack.exit_depth]
At every exit (when $\neg\text{dynamic} \land \neg\text{conflict}$), $\text{depth} = 0$ MUST hold (`E0404` otherwise).

**Limits of the stack verifier.** These are deliberate trade-offs, not guarantees:
- Stores through registers other than SP or a tracked frame pointer are assumed not to overwrite save slots (there is no pointer/alias analysis).
- While $\text{dynamic}$ holds, SP-relative accesses are assumed to target the dynamically allocated area, and `sub`/`and` of SP are assumed to allocate rather than release.
- Indirect jumps (`jmp rax`, `br x16`) are not treated as exits, so an indirect tail call is not checked.
- Win64 `xmm6`–`xmm15` are callee-saved, but no 128-bit vector store/load is in the ISA tables yet, so a function that writes them cannot currently be verified.
- `unchecked(stack)` and `raw_asm` instructions are skipped entirely.

r[aw.stack.frame_locals]
`local name: Type [align(N)]` declarations are permitted only in functions annotated with `frame(auto)` (`E0406` otherwise). `frame(auto)` emits an aligned prologue/epilogue and CFI/SEH unwind metadata automatically. It saves and restores only the frame pointer (`rbp` on x86-64; `x29` and `x30` on AArch64); any other callee-saved register the body writes must be saved explicitly (for example with `save` / `restore`), and r[aw.stack.callee_saved] checks that it was.

### 9.2 Custom Execution Contexts (`ContextVerifyPass`)

r[aw.ctx.contract]
A `handler H in Ctx` executes under the custom ABI declared by `context Ctx`:
- `pinned` registers MUST NOT be written inside `H` (unless permitted).
- Only registers in `pinned ∪ input ∪ scratch` (plus `SP`/`FP`) may be modified (`E0405`).
- Every exit instruction MUST belong to `Ctx.exit` (`E0405` otherwise).

### 9.3 Register Liveness & Clobber Tracking (`LivenessVerifyPass`)

State domain: $L = (\text{init} \subseteq \mathcal{U},\ \text{clob} \subseteq \mathcal{U})$.  
Entry: $\text{init}_0 = \text{entry\_live\_units}$ (parameters, `SP`, `FP`, `XZR`/`LR`).  
Join: $\text{init}' = \text{init}_1 \cap \text{init}_2$ (must-init), $\text{clob}' = \text{clob}_1 \cup \text{clob}_2$ (may-clobber).  
Transfer for instruction $I$: check reads against $\text{clob}$ and $\text{init}$ BEFORE applying clobbers, then set $\text{clob} \leftarrow (\text{clob} \cup (I.\text{clob} \cap \text{init})) \setminus (I.\text{writes} \cup \text{ret}(I))$ and $\text{init} \leftarrow (\text{init} \setminus I.\text{clob}) \cup I.\text{writes} \cup \text{ret}(I)$ (where $\text{ret}(I)$ includes both integer and FP return registers of the callee's ABI).

r[aw.live.initialized]
Reading any register unit $u \in I.\text{reads} \setminus (\text{init} \cup \text{clob})$ emits `E0500`. Idiomatic zeroing (`xor r, r` / `sub r, r` with identical operands) writes without reading.

r[aw.live.clobber_invalidation]
Reading any register unit $u \in I.\text{reads} \cap \text{clob}$ (invalidated by a call, `syscall`, or macro `clobbers(...)`) without an intervening write emits `E0501` with multi-span diagnostics naming both the clobber site and the stale read.

*Known gaps:* $\text{ret}(I)$ is every return register of the callee's ABI, whatever the callee's declared return type; a call does not read its argument registers; `ret` does not read the declared return register. See `docs/LIMITATIONS.md`.

### 9.4 First-Class Per-Bit CPU Flag Verification (`FlagVerifyPass`)

State domain: $F = (\text{defined} \subseteq \text{FlagBits},\ \text{undef} \subseteq \text{FlagBits},\ \text{handles}: \text{Name} \rightharpoonup (\text{FlagBits},\ \text{bool}))$.

r[aw.flags.handle_clobber]
An instruction `inst ... -> h` binds CPU flag handle `h` to its defined flag mask. Consuming `h` (e.g., `je h, .lbl`) after any intervening instruction modifies or undefines a flag bit needed by the consumer emits `E0502`.

r[aw.flags.undef_bit]
Consuming a flag handle whose required condition bits intersect $\text{undef}$ (or are not in $\text{defined}$) emits `E0503`. Partial-flag instructions (such as x86-64 `inc`/`dec`, which preserve `CF`) keep unaffected bits defined.

*Known gap:* only instructions that name a handle (such as `je h, .lbl`) are checked. A conditional branch or `setcc` that reads the flags without naming a handle is not checked at all.

### 9.5 Mandatory Result Checking (`ResultVerifyPass`)

r[aw.result.must_check]
Calling a function annotated `must_check` marks its return register as unchecked unless wrapped in `ignore_result call ...` or paired with `else .err`. Overwriting the unchecked return register, using it as a non-checking operand, or returning without first testing/comparing it emits `E0504`.

*Known gaps:* any `test`/`cmp` of the return register followed by any conditional branch counts as a check on both successors; copies of the return register are not tracked; a later call that overwrites the unchecked register is not reported.

### 9.6 Linear Resource Ownership (`OwnershipVerifyPass`)

State domain: $O = (\text{owned} \subseteq \mathcal{U},\ \text{consumed} \subseteq \mathcal{U})$, joined by union ($\text{owned}_1 \cup \text{owned}_2$, $\text{consumed}_1 \cup \text{consumed}_2$).

r[aw.own.linear_no_leak]
A call returning `owned<T>` marks the ABI return register as owned (if already owned, `E0600` is emitted immediately). Register-to-register `mov dst, src` transfers ownership from `src` to `dst`. Overwriting an owned register (except clearing the return register via identical-operand `xor r, r`, `mov r, 0`, or AArch64 `mov x0, xzr`/`wzr`) or exiting a non-`owned<T>`-returning function with $\text{owned} \neq \emptyset$ emits `E0600`.

r[aw.own.use_after_consume]
Passing an owned value to a `consume<T>` parameter or moving it out marks the source register unit as consumed. Reading any register unit in $\text{consumed}$ before a fresh write emits `E0601`.

*Known gaps:* the zeroing exemption above applies even in functions that do not return `owned<T>`, so zeroing silently drops the obligation; moving into a register that already owns a value is not reported; `lea`/memory aliases are not tracked; untyped calls never consume; only the first call parameter is recognized as `consume<T>`.

### 9.7 Refinement Verification (`RefinementVerifyPass`)

r[aw.refine.nonnull_branch]
Calling a function with `fails(rax == 0)` (or `x0 == 0`) without `else .err` / `ignore_result` marks its return register as `maybe_null`. Dereferencing a `maybe_null` register without first refining it via a combined test-and-branch (`cbz`/`cbnz`) or a `test`/`cmp` followed by a conditional branch emits `E0602`.

*Known gaps:* the refinement is applied to both branch successors, including the null path; only the return register is tracked (not copies or index uses).

### 9.8 Concurrency, Atomics, and Lock-Set Verification (`LockVerifyPass`)

State domain: $K = (\text{must\_held} \subseteq \text{Locks},\ \text{may\_held} \subseteq \text{Locks})$.  
Join: $\text{must\_held}' = \text{must\_held}_1 \cap \text{must\_held}_2$, $\text{may\_held}' = \text{may\_held}_1 \cup \text{may\_held}_2$.

r[aw.conc.atomic_field]
Accessing a struct field typed `atomic<T>` via any instruction other than `lea`, an `atomic.*` pseudo-op, or an instruction with non-`None` memory ordering (`lock_*`, `xchg`, `ldar`, `stlr`, `ldaddal`, etc.) emits `E0603`.

r[aw.conc.guarded_lock]
Accessing a field inside a `guarded(mu)` struct block (other than `lea`), or calling a function annotated `requires_lock(mu)`, requires `mu ∈ must_held` (`E0604` otherwise).

r[aw.conc.lock_balance]
- Calling an `acquires(mu)` function when `mu ∈ may_held` emits `E0605` (double-lock).
- Calling a `releases(mu)` function when `mu ∉ must_held` emits `E0605` (unlock of unheld lock).
- Returning with any lock `lk ∈ may_held` not declared in the enclosing function's `acquires` or `requires_lock` clause emits `E0605` (lock leak, including single-branch leaks).
- A function annotated `acquires(mu)` MUST satisfy `mu ∈ must_held` on all return paths (`E0605` otherwise).

*Known gaps:* a `requires_lock(mu)` function is not required to still hold `mu` on return; lock balance is checked at `ret` only, not at tail jumps.

---

## 10. Escape Hatches, Opt-In Optimization, and Advisory Lints

r[aw.escape.unchecked_raw]
Verification can be suspended granularly per function or block via `unchecked(stack, liveness, flags, results, context, ownership, refinement, locks, all)` or `raw_asm { ... }`. `raw_asm` also shields enclosed instructions from opt-in optimizer rewrites.

r[aw.opt.safe_passes]
By default, `asmwise` preserves programmer instructions verbatim (zero hidden reordering or rewriting). When explicitly enabled via `-O1` / `--optimize`, `fn ... optimize`, or `optimize { ... }`, safe transformations apply:
1. Redundant `mov r, r` elimination.
2. x86-64 encoding shortening (`mov r64, 0` → `xor r32, r32` ONLY when backward CFG flag liveness proves all flags are dead; `mov r64, imm32u` → `mov r32, imm32u`).
3. Unreachable block elimination (DCE).
4. Hot/cold block layout (materializing explicit fallthrough jumps before sinking `is_cold` blocks).
5. Redundant jump-to-next-block elimination.

r[aw.lint.partial_reg]
Partial 8-bit or 16-bit register writes on x86-64 emit advisory warning `W0001`.

r[aw.lint.zero_idiom]
`mov r64, 0` on x86-64 emits advisory warning `W0002` suggesting `zero r` or 32-bit `xor`.

r[aw.lint.self_move]
`mov r, r` with identical register operands emits advisory warning `W0003`.

r[aw.lint.unreachable]
Instructions following an unconditional branch, return, or trap in the same block emit advisory warning `W0004`.

---

## 11. Encoding, Layout, and Object / Debug / Unwind Emission

r[aw.enc.isa_match]
Instructions are encoded from the literal ISA tables in `data/isa/*.csv` for x86-64 and AArch64. Unknown mnemonics, invalid operand combinations, x86-64 high-byte registers (`ah`/`bh`/`ch`/`dh`) combined with REX prefixes, `rsp` as a SIB index, or unsupported AArch64 pre/post-indexed forms emit `E0700`.

r[aw.enc.range_bounds]
Immediates, memory displacements (signed 32-bit on x86-64; scaled uimm12/simm7 on AArch64), and local branch targets (26-bit `b`/`bl`, 19-bit `b.cc`/`cbz`/`cbnz`) out of encodable range emit `E0701`.

r[aw.enc.label_resolve]
Function-local `.label` branch displacements converge via fixpoint branch relaxation (keeping x86-64 `call` 5-byte `rel32`). Any local `.label` unresolved after layout convergence emits `E0702`.

r[aw.obj.format_unwind]
Object emission via LLVM MC supports **ELF64**, **Mach-O64** (with `_` symbol mangling), and **PE/COFF64** for both x86-64 and AArch64, emitting default-on **DWARF v5** (`.debug_info`, `.debug_abbrev`, `.debug_line`, `.debug_str`, `.eh_frame`), **Win64/WinARM64 SEH** (`.pdata`/`.xdata`), and **Mach-O compact unwind**. Unsupported targets, relocations, or output I/O errors emit `E0703`.

---

## Appendix A: Diagnostics Catalog (Generated from `data/diagnostics.toml`)

<!-- BEGIN GENERATED: diagnostics -->
| Code | Severity | Category | Spec Rule | Description |
|---|---|---|---|---|
| `E0001` | error | `lexer` | `r[aw.lex.chars]` | unexpected character in input |
| `E0002` | error | `lexer` | `r[aw.lex.literals]` | unterminated string or character literal |
| `E0003` | error | `lexer` | `r[aw.lex.literals]` | invalid integer literal |
| `E0010` | error | `parser` | `r[aw.syntax.grammar]` | unexpected token |
| `E0011` | error | `parser` | `r[aw.syntax.ident]` | expected identifier |
| `E0012` | error | `parser` | `r[aw.syntax.type_expr]` | expected type expression |
| `E0013` | error | `parser` | `r[aw.syntax.expr_prec]` | expected expression |
| `E0014` | error | `parser` | `r[aw.syntax.operand]` | expected operand |
| `E0015` | error | `parser` | `r[aw.syntax.attributes]` | invalid attribute or modifier |
| `E0100` | error | `import` | `r[aw.mod.import_resolve]` | imported file not found |
| `E0101` | error | `import` | `r[aw.mod.acyclic]` | cyclic module import detected |
| `E0110` | error | `comptime` | `r[aw.comptime.eval]` | expression is not a compile-time constant |
| `E0111` | error | `comptime` | `r[aw.comptime.static_assert]` | static_assert failed |
| `E0112` | error | `comptime` | `r[aw.comptime.div_zero]` | division or modulo by zero in comptime expression |
| `E0120` | error | `macro` | `r[aw.macro.arity_lookup]` | unknown macro or argument mismatch |
| `E0121` | error | `macro` | `r[aw.macro.recursion_limit]` | macro expansion recursion limit exceeded |
| `E0122` | error | `macro` | `r[aw.macro.typed_params]` | macro argument does not satisfy typed parameter constraint |
| `E0200` | error | `type` | `r[aw.type.resolve]` | undefined symbol or type |
| `E0201` | error | `type` | `r[aw.type.unique_decl]` | duplicate declaration in same scope |
| `E0202` | error | `type` | `r[aw.type.struct_layout]` | struct field layout overlap or misalignment |
| `E0203` | error | `type` | `r[aw.type.field_lookup]` | unknown field on struct or bitstruct |
| `E0204` | error | `type` | `r[aw.type.mem_width]` | memory operand width mismatch against typed field |
| `E0205` | error | `type` | `r[aw.type.static_init]` | invalid static aggregate or dispatch table initializer |
| `E0206` | error | `type` | `r[aw.type.bitstruct]` | bitstruct field exceeds backing integer width or overlaps |
| `E0207` | error | `type` | `r[aw.type.compat]` | incompatible pointer or function signature type |
| `E0300` | error | `register` | `r[aw.reg.phys_lookup]` | unknown physical register for target architecture |
| `E0301` | error | `register` | `r[aw.reg.alias_disjoint]` | overlapping physical register alias in same scope |
| `E0302` | error | `register` | `r[aw.reg.subreg_proj]` | invalid subregister projection for register width |
| `E0303` | error | `regalloc` | `r[aw.reg.nospill_alloc]` | cannot allocate symbolic register without spilling |
| `E0400` | error | `abi` | `r[aw.abi.contract]` | unknown or incompatible ABI for target architecture |
| `E0401` | error | `stack` | `r[aw.stack.merge_depth]` | inconsistent stack depth at control-flow merge point |
| `E0402` | error | `stack` | `r[aw.stack.call_align]` | stack pointer misaligned at call site |
| `E0403` | error | `stack` | `r[aw.stack.callee_saved]` | callee-saved register modified without restoration before return |
| `E0404` | error | `stack` | `r[aw.stack.exit_depth]` | non-zero stack depth on function exit |
| `E0405` | error | `context` | `r[aw.ctx.contract]` | handler violates custom execution context contract |
| `E0406` | error | `stack` | `r[aw.stack.frame_locals]` | local stack variable requires frame(auto) |
| `E0500` | error | `liveness` | `r[aw.live.initialized]` | use of uninitialized register or stack local |
| `E0501` | error | `liveness` | `r[aw.live.clobber_invalidation]` | use of register binding invalidated by clobber |
| `E0502` | error | `flags` | `r[aw.flags.handle_clobber]` | CPU flags bound to handle were overwritten before use |
| `E0503` | error | `flags` | `r[aw.flags.undef_bit]` | CPU flag bit read is undefined by producer instruction |
| `E0504` | error | `results` | `r[aw.result.must_check]` | must_check call result used or dropped without checking failure condition |
| `E0600` | error | `ownership` | `r[aw.own.linear_no_leak]` | owned resource leaked on function exit path |
| `E0601` | error | `ownership` | `r[aw.own.use_after_consume]` | use of owned resource after move or consumption |
| `E0602` | error | `refinement` | `r[aw.refine.nonnull_branch]` | tagged or nullable value used without required tag/non-null refinement |
| `E0603` | error | `concurrency` | `r[aw.conc.atomic_field]` | non-atomic access to atomic<T> field |
| `E0604` | error | `concurrency` | `r[aw.conc.guarded_lock]` | access to guarded field without holding required lock |
| `E0605` | error | `concurrency` | `r[aw.conc.lock_balance]` | lock leaked, double-locked, or double-unlocked along control-flow path |
| `E0700` | error | `encode` | `r[aw.enc.isa_match]` | unknown instruction mnemonic or unsupported operand combination |
| `E0701` | error | `encode` | `r[aw.enc.range_bounds]` | immediate or branch displacement out of encodable range |
| `E0702` | error | `encode` | `r[aw.enc.label_resolve]` | unresolved label or symbol reference |
| `E0703` | error | `object` | `r[aw.obj.format_unwind]` | unsupported relocation or object format write failure |
| `W0001` | warning | `lint` | `r[aw.lint.partial_reg]` | partial-register write may incur false dependency or stall |
| `W0002` | warning | `lint` | `r[aw.lint.zero_idiom]` | suboptimal zeroing encoding; consider 'zero reg' or 32-bit xor |
| `W0003` | warning | `lint` | `r[aw.lint.self_move]` | redundant register-to-register self-move |
| `W0004` | warning | `lint` | `r[aw.lint.unreachable]` | unreachable instruction after unconditional control transfer |
<!-- END GENERATED: diagnostics -->
