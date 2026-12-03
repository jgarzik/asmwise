export type CodeLanguage = "aw" | "asm" | "bash";

export interface DiagnosticDemo {
  id: string;
  code: string;
  title: string;
  specRule: string;
  brokenFilename: string;
  fixedFilename: string;
  summary: string;
  brokenCode: string;
  brokenLine: number;
  diagnosticOutput: string;
  fixedCode: string;
  fixedLine: number;
  fixNote: string;
}

export interface VerifierItem {
  id: string;
  name: string;
  codes: string;
  specRule: string;
  summary: string;
  snippet: string;
}

export interface ComparisonRow {
  capability: string;
  traditional: string;
  asmwise: string;
  systemsLang: string;
}

export interface PipelineStage {
  id: string;
  step: string;
  title: string;
  subtitle: string;
  details: string;
  artifacts: string[];
}

export interface ResourceLink {
  title: string;
  path: string;
  href: string;
  badge: string;
  description: string;
}

const GITHUB_REPO_URL = "https://github.com/jgarzik/asmwise";

export const GITHUB_LINKS = {
  repo: GITHUB_REPO_URL,
  spec: `${GITHUB_REPO_URL}/blob/main/spec/SPEC.md`,
  userGuide: `${GITHUB_REPO_URL}/blob/main/docs/USER_GUIDE.md`,
  asm2aw: `${GITHUB_REPO_URL}/blob/main/docs/ASM2AW.md`,
  design: `${GITHUB_REPO_URL}/blob/main/DESIGN.md`,
  readme: `${GITHUB_REPO_URL}/blob/main/README.md`,
  license: `${GITHUB_REPO_URL}/blob/main/LICENSE`,
  issues: `${GITHUB_REPO_URL}/issues`,
} as const;

export const HERO_METRICS = [
  { label: "Hidden Spills", value: "0", detail: "Exact emitted instructions" },
  {
    label: "Target ISAs",
    value: "2 ISAs",
    detail: "x86-64 & aarch64 native",
  },
  { label: "Legacy Dialects", value: "6", detail: "GAS, NASM, MASM, armasm64" },
  { label: "asm2aw Speed", value: "1.3–3.5M", detail: "LOC/sec, zero LLVM dep" },
] as const;

export const HERO_VERIFICATION_TELEMETRY = [
  {
    check: "Stack & ABI",
    rule: "r[aw.stack.*]",
    detail: "16-byte call alignment & callee-saved",
  },
  {
    check: "Register Liveness",
    rule: "r[aw.live.*]",
    detail: "Use-after-clobber & subregister aliases",
  },
  {
    check: "Per-Bit Flags",
    rule: "r[aw.flags.*]",
    detail: "RFLAGS (x86-64) & NZCV (aarch64)",
  },
  {
    check: "Linear Ownership",
    rule: "r[aw.own.*]",
    detail: "Zero leaks across every exit path",
  },
] as const;

export const TASTE_CODE = `struct Item layout(explicit) {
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
}`;

export const TASTE_CALLOUTS = [
  {
    badge: "layout(explicit)",
    detail: "Compile-time verified byte offsets & field-width checks on [item.value].",
  },
  {
    badge: "fails(rax == 0) must_check",
    detail: "Mandatory error handling — forgetting else .error is a hard E0504 error.",
  },
  {
    badge: "owned<Item> @ rax",
    detail:
      "Linear resource tracking guarantees every path either returns or consumes item.",
  },
  {
    badge: "frame(auto)",
    detail: "Generates balanced prologue/epilogue plus DWARF v5, SEH, or compact unwind.",
  },
] as const;

export const DIAGNOSTIC_DEMOS: DiagnosticDemo[] = [
  {
    id: "clobber",
    code: "E0501",
    title: "Register Clobber",
    specRule: "r[aw.live.clobber_invalidation]",
    brokenFilename: "err_clobber.aw",
    fixedFilename: "safe_clobber.aw",
    summary:
      "Detects reading a caller-saved register (rcx) whose value was silently invalidated by a call.",
    brokenCode: `extern fn ext_fn() abi(sysv64)

fn bad_clobber(x: u64 @ rdi) -> u64 @ rax abi(sysv64) frame(auto) {
    reg len: u64 = rcx
    mov len, x
    call ext_fn
    add len, 1      // rcx was clobbered by sysv64 call!
    mov rax, len
    return
}`,
    brokenLine: 7,
    diagnosticOutput: `error[E0501]: use of register binding invalidated by clobber
  --> err_clobber.aw:7:9
   |
 6 |     call ext_fn
   |     ----------- caller-saved register \`rcx\` clobbered by abi(sysv64)
 7 |     add len, 1
   |         ^^^ binding \`len\` (rcx) is no longer live here
   = note: spec rule r[aw.live.clobber_invalidation]`,
    fixedCode: `extern fn ext_fn() abi(sysv64)

fn safe_clobber(x: u64 @ rdi) -> u64 @ rax abi(sysv64) frame(auto) {
    reg len: u64 = rbx   // callee-saved, preserved by frame(auto)
    mov len, x
    call ext_fn
    add len, 1
    mov rax, len
    return
}`,
    fixedLine: 4,
    fixNote:
      "Binding len to callee-saved rbx (saved and restored automatically by frame(auto)) preserves liveness across ext_fn.",
  },
  {
    id: "flags",
    code: "E0502",
    title: "CPU Flag Clobber",
    specRule: "r[aw.flags.handle_clobber]",
    brokenFilename: "err_flags_clobbered.aw",
    fixedFilename: "safe_flags.aw",
    summary:
      "Tracks RFLAGS/NZCV at per-bit granularity and rejects branches reading flags overwritten by an intervening instruction.",
    brokenCode: `fn bad_flags(a: u64 @ rdi, b: u64 @ rsi) -> u64 @ rax abi(sysv64) {
    cmp a, b -> f
    add a, 1        // overwrites ZF/SF/CF/OF in RFLAGS!
    je f, .eq
    zero rax
    ret
.eq:
    mov rax, 1
    ret
}`,
    brokenLine: 4,
    diagnosticOutput: `error[E0502]: CPU flags bound to handle were overwritten before use
  --> err_flags_clobbered.aw:4:8
   |
 2 |     cmp a, b -> f
   |                 - flag handle \`f\` defined here (ZF, CF, SF, OF)
 3 |     add a, 1
   |     -------- instruction clobbers ZF required by \`je\`
 4 |     je f, .eq
   |        ^ invalidated flag handle \`f\`
   = note: spec rule r[aw.flags.handle_clobber]`,
    fixedCode: `fn safe_flags(a: u64 @ rdi, b: u64 @ rsi) -> u64 @ rax abi(sysv64) {
    cmp a, b -> f
    lea a, [a + 1]  // LEA leaves RFLAGS untouched
    je f, .eq
    zero rax
    ret
.eq:
    mov rax, 1
    ret
}`,
    fixedLine: 3,
    fixNote:
      "Using lea a, [a + 1] keeps RFLAGS intact so flag handle f remains valid for je f, .eq.",
  },
  {
    id: "ownership",
    code: "E0600",
    title: "Ownership Leak",
    specRule: "r[aw.own.linear_no_leak]",
    brokenFilename: "err_ownership_leak.aw",
    fixedFilename: "safe_ownership.aw",
    summary:
      "Enforces linear ownership on owned<T> pointers across every CFG exit path with zero runtime overhead.",
    brokenCode: `struct Res { x: u64 }
extern fn make_res() -> owned<Res> @ rax abi(sysv64)

fn leak() abi(sysv64) frame(auto) {
    call make_res()
    return          // owned<Res> in rax leaked on exit!
}`,
    brokenLine: 6,
    diagnosticOutput: `error[E0600]: owned resource leaked on function exit path
  --> err_ownership_leak.aw:6:5
   |
 5 |     call make_res()
   |     --------------- linear value \`owned<Res>\` acquired in \`rax\`
 6 |     return
   |     ^^^^^^ resource still live at function exit without transfer or consume
   = note: spec rule r[aw.own.linear_no_leak]`,
    fixedCode: `struct Res { x: u64 }
extern fn make_res() -> owned<Res> @ rax abi(sysv64)
extern fn free_res(r: consume<Res> @ rdi) abi(sysv64)

fn no_leak() abi(sysv64) frame(auto) {
    call make_res()
    call free_res(rax)
    return
}`,
    fixedLine: 7,
    fixNote:
      "Passing rax into a consume<Res> parameter discharges the linear obligation before returning.",
  },
  {
    id: "stack",
    code: "E0401",
    title: "Stack Imbalance",
    specRule: "r[aw.stack.merge_depth]",
    brokenFilename: "err_stack_merge.aw",
    fixedFilename: "safe_stack_merge.aw",
    summary:
      "Verifies exact stack pointer delta at every basic-block merge point, call site, and return instruction.",
    brokenCode: `fn bad_stack_merge(x: u64 @ rdi) abi(sysv64) {
    push rbx
    test x, x
    jz .done        // enters .done with RSP delta = -8
    pop rbx         // enters .done with RSP delta = 0
.done:
    ret
}`,
    brokenLine: 6,
    diagnosticOutput: `error[E0401]: inconsistent stack depth at control-flow merge point
  --> err_stack_merge.aw:6:1
   |
 4 |     jz .done
   |     -------- incoming edge has stack depth -8 bytes
 5 |     pop rbx
   |     ------- fallthrough edge has stack depth 0 bytes
 6 | .done:
   | ^^^^^^ merge point stack depth mismatch
   = note: spec rule r[aw.stack.merge_depth]`,
    fixedCode: `fn safe_stack_merge(x: u64 @ rdi) abi(sysv64) {
    push rbx
    test x, x
    jz .done
    add rbx, x
.done:
    pop rbx         // both paths restore rbx before ret
    ret
}`,
    fixedLine: 7,
    fixNote:
      "Both branches enter .done at identical stack depth (-8 bytes) and restore rbx cleanly before ret.",
  },
];

export const ASM2AW_LEGACY_NASM = `; Existing NASM x86-64 routine (sum_u64.asm)
section .text
global sum_u64

sum_u64:
    xor eax, eax
    test rsi, rsi
    jz .done
.loop:
    add rax, [rdi]
    add rdi, 8
    dec rsi
    jnz .loop
.done:
    ret`;

export const ASM2AW_TRANSLATED = `// Generated via: asm2aw --dialect=nasm sum_u64.asm -o sum_u64.aw
// Then progressively tighten with named regs & static checks
pub fn sum_u64(ptr: ptr<u64> @ rdi, len: u64 @ rsi)
    -> u64 @ rax
    abi(sysv64)
{
    reg acc: u64 = rax
    zero acc
    br.zero len, .done
.loop:
    add acc, [ptr]
    add ptr, 8
    sub len, 1 -> f
    jnz f, .loop
.done:
    return
}`;

export const CROSS_TARGET_CLI = `# Assemble x86-64 Linux ELF64 object (DWARF v5 + .eh_frame on by default)
./build/asmwise --target x86_64-linux-elf -o foo.o foo.aw

# Assemble aarch64 macOS Mach-O64 object (compact unwind + DWARF v5)
./build/asmwise --target aarch64-macos-macho -o foo.o foo.aw

# Assemble x86-64 Windows PE/COFF64 object (Win64 SEH .pdata/.xdata)
./build/asmwise --target x86_64-windows-coff -o foo.obj foo.aw

# Static verification only, or inspect lowered MIR / CFG
./build/asmwise --check foo.aw
./build/asmwise --dump-mir --dump-cfg foo.aw

# Drop-in GNU/macOS \`as\` mode — pipe straight from clang or gcc
clang -O2 -S -o - foo.c | ./build/asmwise --64 --noexecstack -o foo.o -

# Batch-translate existing GAS / NASM / MASM / armasm64 trees
./build/asm2aw --dialect=nasm -I include/ --out-dir out_aw/ --stats src/*.asm`;

export const VERIFIERS: VerifierItem[] = [
  {
    id: "stack-abi",
    name: "Stack Depth, Alignment & ABI",
    codes: "E0400–E0406",
    specRule: "r[aw.stack.*]",
    summary:
      "Proves balanced stack deltas across every CFG merge, 16-byte alignment at calls, callee-saved restoration, and valid tail calls across 5 ABIs.",
    snippet: "abi(sysv64) frame(auto)",
  },
  {
    id: "liveness",
    name: "Register Liveness & Aliases",
    codes: "E0301, E0500–E0501",
    specRule: "r[aw.live.*]",
    summary:
      "Catches use-before-init, use-after-clobber across calls or macros, and overlapping subregister alias collisions (rax / eax / al).",
    snippet: "reg count: u64 = rax  // count.u32",
  },
  {
    id: "flags",
    name: "Per-Bit CPU Flag Tracking",
    codes: "E0502–E0503",
    specRule: "r[aw.flags.*]",
    summary:
      "Models every individual bit in RFLAGS (x86-64) and NZCV (aarch64), rejecting branches that read undefined or overwritten flags.",
    snippet: "cmp a, b -> f ; je f, .eq",
  },
  {
    id: "must-check",
    name: "Mandatory Error Returns",
    codes: "E0504",
    specRule: "r[aw.result.must_check]",
    summary:
      "Contracts like fails(rax == 0) must_check require explicit handling via call ... else or an audited ignore_result.",
    snippet: "call malloc(n) else .oom",
  },
  {
    id: "ownership",
    name: "Linear Resource Ownership",
    codes: "E0600–E0601",
    specRule: "r[aw.own.*]",
    summary:
      "Tracks owned<T> and consume<T> linearly through registers and stack slots to rule out leaks and use-after-free at assembly time.",
    snippet: "-> owned<Item> @ rax",
  },
  {
    id: "refinement",
    name: "Tag & Nullability Refinement",
    codes: "E0602",
    specRule: "r[aw.refine.*]",
    summary:
      "Narrows tagged unions and nullable pointers along match arms and null checks before permitting typed field dereferences.",
    snippet: "match tag { Some(p) => [p.val] }",
  },
  {
    id: "concurrency",
    name: "Atomic & Lock-Set Contracts",
    codes: "E0603–E0605",
    specRule: "r[aw.conc.*]",
    summary:
      "Prevents non-atomic access to atomic<T> fields, enforces guarded(mutex) lock-set membership, and catches double-locks or leaked locks.",
    snippet: "field: u64 guarded(mu)",
  },
];

export const COMPARISON_ROWS: ComparisonRow[] = [
  {
    capability: "Exact instruction & register control",
    traditional: "Full control",
    asmwise: "Full control (exact emission by default)",
    systemsLang: "Compiler chooses; inline asm is opaque",
  },
  {
    capability: "Zero hidden register spills",
    traditional: "Manual",
    asmwise: "Guaranteed (no-spill symbolic alloc opt-in)",
    systemsLang: "No — optimizer may spill unpredictably",
  },
  {
    capability: "Static stack, ABI & clobber verification",
    traditional: "None",
    asmwise: "Checked on every CFG path by default",
    systemsLang: "Managed implicitly by compiler",
  },
  {
    capability: "Per-bit flag, ownership & lock checks",
    traditional: "None",
    asmwise: "RFLAGS/NZCV, owned<T>, guarded(mu)",
    systemsLang: "Varies (Rust ownership; no CPU flag model)",
  },
  {
    capability: "Object & unwind/debug emission",
    traditional: "Manual .cfi_* / .seh_* directives",
    asmwise: "Automatic DWARF v5, SEH & compact unwind",
    systemsLang: "Automatic",
  },
  {
    capability: "Legacy assembly interop",
    traditional: "Single dialect per tool",
    asmwise: "Drop-in as mode + 6-dialect asm2aw",
    systemsLang: "External assembler required",
  },
];

export const PIPELINE_STAGES: PipelineStage[] = [
  {
    id: "tables",
    step: "01",
    title: "Table-Driven Spec & ISA",
    subtitle: "data/*.{toml,csv} -> constexpr C++23",
    details:
      "Instruction encodings, register/subregister hierarchies, 5 ABI contracts, pseudo-ops, and traceable diagnostics live in declarative TOML/CSV files compiled by stdlib-only Python 3.12 into constexpr C++23 tables.",
    artifacts: ["spec/lexical.toml", "data/isa/*", "build/gen/*.hpp"],
  },
  {
    id: "frontend",
    step: "02",
    title: "Pratt Parser, Comptime & Sema",
    subtitle: ".aw -> AST -> Typed HIR",
    details:
      "Semantic module imports (parsed once, zero textual preprocessor), hygienic typed macros with explicit clobbers(...), and comptime reflection over fields(T), sizeof, and offsetof.",
    artifacts: ["spec/grammar.peg", "Arena AST", "Typed HIR"],
  },
  {
    id: "mir",
    step: "03",
    title: "Mir<Arch> Static Verifiers",
    subtitle: "CFG, Liveness, Flags, Ownership, Locks",
    details:
      "All 7 static verification passes run over the machine IR control-flow graph. Safe optimizations (-O1) are strictly opt-in; default mode preserves the exact instructions you authored.",
    artifacts: ["Mir<X86_64>", "Mir<AArch64>", "7 Verifier Lattices"],
  },
  {
    id: "emit",
    step: "04",
    title: "Direct Encoder & Object Writer",
    subtitle: "ELF64 · Mach-O64 · PE/COFF64",
    details:
      "Direct table-driven machine-code encoders (oracle-tested byte-for-byte against llvm-mc, nasm, and aarch64-as) feed LLVM MC to emit native objects with DWARF v5, Win64 SEH, and Mach-O compact unwind.",
    artifacts: ["ELF64", "Mach-O64", "PE/COFF64"],
  },
];

export const QUICKSTART_COMMANDS = `# Clone and build (C++23 Clang 18+ or GCC 13+, LLVM 18+, Python 3.12+)
git clone https://github.com/jgarzik/asmwise.git
cd asmwise
make BUILD=release

# Run the complete verification suite (unit, diag, diff oracle, e2e, spec)
make test

# Static-check and assemble a .aw module
./build/asmwise --check example.aw
./build/asmwise --target x86_64-linux-elf -o example.o example.aw`;

export const GITHUB_RESOURCES: ResourceLink[] = [
  {
    title: "Formal Language Specification",
    path: "spec/SPEC.md",
    href: GITHUB_LINKS.spec,
    badge: "Single Source of Truth",
    description:
      "Authoritative specification with traceable r[aw.*] normative rules, formal verifier lattices, executable PEG grammar, and CI-synced tables.",
  },
  {
    title: "User Guide & Reference",
    path: "docs/USER_GUIDE.md",
    href: GITHUB_LINKS.userGuide,
    badge: "Tutorial & CLI",
    description:
      "Practical guide to .aw syntax, types, ABIs, pseudo-ops, hygienic macros, comptime reflection, -O1 passes, OS as mode, and diagnostics.",
  },
  {
    title: "asm2aw Translator Guide",
    path: "docs/ASM2AW.md",
    href: GITHUB_LINKS.asm2aw,
    badge: "6 Legacy Dialects",
    description:
      "Convert GAS (AT&T, Intel, AArch64), NASM/YASM, MASM/ML64, and MSVC armasm64 trees into .aw with built-in preprocessing and --out-dir batching.",
  },
  {
    title: "Architecture & Design Blueprint",
    path: "DESIGN.md",
    href: GITHUB_LINKS.design,
    badge: "Compiler Internals",
    description:
      "Deep dive into the C++23 (-fno-exceptions -fno-rtti) arena architecture, TOML/CSV codegen schemas, MIR verifiers, and encoder design.",
  },
  {
    title: "Source Code & Test Suites",
    path: "jgarzik/asmwise",
    href: GITHUB_LINKS.repo,
    badge: "GPL-3.0",
    description:
      "Browse the full C++23 codebase, differential encoding oracle tests, negative diagnostic corpus, and Linux/macOS/Windows CI workflows.",
  },
  {
    title: "Issues & Contributions",
    path: "jgarzik/asmwise/issues",
    href: GITHUB_LINKS.issues,
    badge: "Open Source",
    description:
      "Report ISA edge cases, request new verifier rules, inspect open milestones, or contribute tests and dialect support via GitHub.",
  },
];
