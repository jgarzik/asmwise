# What the `asmwise` checks catch, and what they miss

`asmwise` is an early, experimental project. Its static checks catch many common
assembly mistakes, but they are not a proof that a program is correct. This page lists,
per check, what is modelled and the gaps we know about. Each gap below was reproduced
with a short program; if you find another one, please
[open an issue](https://github.com/jgarzik/asmwise/issues) with the smallest program
that shows it.

General rules that apply to every check:

- **One function at a time.** Each function is checked on its own. `extern fn`
  signatures (`fails(...)`, `owned<T>`, `consume<T>`, `acquires(...)`, ...) are trusted
  as written, and are not checked against the callee's code.
- **No pointer analysis.** Memory accessed through an arbitrary register is not
  tracked. The checks only reason about registers and, for the stack check, stack slots
  at offsets known at assembly time.
- **Escape hatches are trusted.** Code inside `raw_asm { ... }` and the categories named
  in `unchecked(...)` is not checked at all.
- **Untyped calls** (`call foo` instead of `call foo(args)`) are assumed to follow the
  caller's ABI. Their arguments are not checked.

## Stack depth, alignment and callee-saved registers (`E0401`–`E0404`)

**Modelled.** The checker records which *value* each register and each known stack slot
holds: either "the value callee-saved register R had on entry" or "unknown". At every
`ret`, and at every direct jump to a label outside the function (a tail call), each
callee-saved register must hold its own entry value, and the stack depth must be zero.
This catches registers restored in the wrong order (`push rbx; push r12; pop rbx;
pop r12`), save slots that get overwritten, and tail calls made while a register is
still modified or the stack is still allocated. It accepts saves to another register,
to `[rsp + k]`, to the Win64 home area or to the SysV red zone. It tracks the frame
pointer when it is set from SP, so `mov rsp, rbp`, `lea rsp, [rbp - k]`, `leave` and
`mov sp, x29` epilogues work, including after a dynamic `sub rsp, reg`.

A randomized test (`tests/unit/test_verify_stack_fuzz.cpp`) compares the checker with a
concrete emulator on 6,000 generated programs (600 in sanitizer builds) covering pushes
and pops, register pairs, moves, swaps, stack-slot loads and stores, SP adjustments and
branches. They must agree on every program.

**Not modelled / known gaps.**

- A store through a pointer register (not SP or the tracked frame pointer) is assumed
  not to overwrite a save slot.
- After a `sub`/`and` of SP by an amount not known statically, SP-relative accesses are
  assumed to target the newly allocated area.
- Indirect jumps (`jmp rax`, `br x16`) are not treated as function exits, so an indirect
  tail call is not checked.
- Win64 `xmm6`–`xmm15` are callee-saved, but there is no 128-bit vector load/store in
  the instruction tables yet, so a Win64 function that writes them cannot be verified
  (it is rejected).
- `frame(auto)` saves and restores only the frame pointer (and, on AArch64, the link
  register). It does **not** save other callee-saved registers you write. Use `save` /
  `restore` (or `push`/`pop`, `stp`/`ldp`) for those.

## Register liveness (`E0500`, `E0501`)

**Modelled.** Reading a register that was never written on some path (`E0500`), or one
that a call, `syscall` or a macro's `clobbers(...)` may have overwritten (`E0501`).

**Known gaps.**

- Every ABI return register (`rax`, `rdx`, `xmm0`, `xmm1`, or `x0`, `x1`, ...) counts as
  written after any call, even when the callee returns nothing. So `call void_fn;
  mov rax, rdx` is accepted.
- Call arguments are not checked. A call does not count as reading its argument
  registers, so passing an uninitialized or already-clobbered register to a call is
  accepted.
- `ret` does not count as reading the declared return register, so a function declared
  `-> u64 @ rax` that never sets `rax` is accepted.

## CPU flags (`E0502`, `E0503`)

**Modelled.** Flags bound to a named handle (`cmp a, b -> f` ... `je f, .lbl`) are
tracked per bit. Consuming the handle after an instruction overwrote or left undefined a
bit the consumer needs is an error. For example, x86-64 `inc` keeps `CF`, so `jc f`
after `inc` is accepted.

**Known gaps.**

- Only handle-based flag reads are checked. A plain `cmp a, b` / `call f` / `je .lbl`
  sequence, or `imul` followed by `jz`, is accepted. Use flag handles where the flags
  matter.

## Mandatory result checks (`E0504`) and null refinement (`E0602`)

**Modelled.** A `must_check` result must be handled with `call ... else .err`, explicitly
dropped with `ignore_result`, or tested before use. A result that may be null (from
`fails(rax == 0)` / `fails(x0 == 0)`) must be refined before it is dereferenced.

**Known gaps.**

- Any `test`/`cmp` of the result followed by any conditional branch counts as a check,
  on **both** branch targets. Dereferencing the result on the failure path (`test rax,
  rax; jnz .ok; mov [rax], 1`) is accepted, and so is a branch on an unrelated condition
  (`test rax, rax; jo .x`).
- Only the return register itself is tracked. Copying it (`mov rcx, rax; mov [rcx], 1`)
  or using it as an index register bypasses the check.
- Overwriting an unchecked result with another call is not reported.

## Ownership (`E0600`, `E0601`)

**Modelled.** An `owned<T>` value must reach a `consume<T>` parameter of a typed call,
or be returned from an `owned<T>` function, on every path (`E0600`). Use after a
consuming typed call is rejected (`E0601`). Plain register-to-register `mov` moves
ownership.

**Known gaps.**

- Zeroing the register that holds an owned value (`xor eax, eax`, `mov rax, 0`) is
  treated as a deliberate drop, even in functions that do not return `owned<T>`. That
  means the leak is not reported.
- Moving a new owned value into a register that already owns one is not reported.
- Aliases made with `lea` or through memory are not tracked, so a use after free
  through such an alias is accepted.
- Untyped calls (`mov rdi, rax; call drop; call drop`) do not consume, so a double free
  written this way is accepted. Use typed calls (`call drop(obj)`).
- False rejection: only the first parameter of a call is recognized as `consume<T>`.
  Passing an owned value to a `consume<T>` parameter in any later position (`call
  drop2(0, rax)` where `drop2(flags @ rdi, o: consume<Obj> @ rsi)`) reports `E0600`.

## Locks and atomics (`E0603`–`E0605`)

**Modelled.** Non-atomic instructions on `atomic<T>` fields are rejected. Fields in
`guarded(mu)` blocks and calls to `requires_lock(mu)` functions require `mu` to be held
on every path. The checker also reports double-locks, unlocks of a lock that is not
held, locks leaked on return (including on only one branch), and `acquires(mu)`
functions that do not hold `mu` on every return.

**Known gaps.**

- A function declared `requires_lock(mu)` may release `mu` and return without error.
- Lock balance is checked only at `ret`, not at tail jumps.

## Field widths and register aliases (`E0204`, `E0301`)

**Modelled.** A register operand's width must match the typed field it accesses, and
two live bindings may not overlap the same physical register.

**Known gaps.**

- An explicit size keyword wider than the field (`mov qword [p.f], 0` on a `u32` field)
  is not compared against the field width, so the store can overwrite the next field.
- False rejection: loading a scalar `f32`/`f64` field into an XMM register (`movss xmm0,
  [p.x]`, `movsd`) reports `E0204`, because the full 128-bit register width is used
  instead of the instruction's access width.

## Advisory lints

- Lints run on generated code as well as your own, so a typed call that passes a
  literal `0` can trigger `W0002` ("suboptimal 64-bit zeroing") for the `mov` the
  assembler emitted itself.

## Instruction coverage

The encoders implement a subset of each ISA, listed in `data/isa/*.csv`; `make test-diff`
compares a set of encodings byte for byte against `llvm-mc`, `nasm` and
`aarch64-linux-gnu-as`. Notable gaps include 128-bit vector loads and stores, and AArch64
pre/post-indexed `str`/`ldr` (pre/post-indexed `stp`/`ldp` are supported). Forms outside
the tables are rejected with `E0700`.
