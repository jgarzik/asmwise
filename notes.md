# **A better assembly language: NASM++**

After studying NASM and apython, I think there is a substantial, underexplored opportunity between traditional assembly language and systems programming languages such as C, Rust and Zig.

Most attempts to improve assembly language eventually turn into something resembling C. I would deliberately avoid that direction.

**My ideal next-generation assembly language would preserve the programmer's control over the machine while radically reducing the amount of bookkeeping the programmer must perform.**

It would borrow Rust's philosophy of compile-time correctness, modern compiler techniques for static analysis, and NASM's direct, readable representation of x86-64 instructions.

For discussion, I'll call this hypothetical language **NASM++**.

Its fundamental design principles would be:

- **Zero-cost abstractions.** Most language protections should disappear entirely at assembly time.
- **Predictable machine code.** No mysterious optimizer rewriting the programmer's carefully selected instructions.
- **Explicit resource control.** Registers, stack memory, flags and instruction selection remain under programmer control.
- **Safety through static analysis.** Catch incorrect register usage, ABI violations, memory operand widths, stack corruption and other errors before execution.
- **Progressive adoption.** Existing NASM code should continue to work, with enhanced features adopted incrementally.
- **No runtime dependencies.** No garbage collector, mandatory runtime, implicit allocator or exception machinery.

## **1. What apython tells us about the shortcomings of assembly language**

Your project is a particularly valuable case study because it is not a collection of small assembly routines. It is an entire programming language implementation, including a compiler, interpreter, object model, allocator and free-threaded runtime.

The most revealing document in the repository is [STYLE.md](https://github.com/jgarzik/apython/blob/main/STYLE.md?utm_source=chatgpt.com), supplemented by your architecture guidance and custom static analysis rules.

A considerable portion of this infrastructure exists to compensate for information that NASM does not understand.

| Existing apython mechanism    | Missing language capability                |
| ----------------------------- | ------------------------------------------ |
| Function declaration macros   | First-class functions and ABI declarations |
| Register convention comments  | Named registers and register contracts     |
| Named stack-offset constants  | First-class stack variables                |
| Field-width linting           | Typed memory operands                      |
| Stack alignment linting       | Stack-state analysis                       |
| Callee-saved register linting | Register preservation analysis             |
| Error-return checking         | Mandatory result handling                  |
| Thread-state access macros    | Typed thread-local storage                 |
| Reference-counting macros     | Ownership semantics                        |
| Static type-table validation  | Typed aggregate initialization             |
| Opcode handler conventions    | Custom calling conventions                 |
| Encoding linting              | Instruction-selection diagnostics          |

Your latest style document even defines distinct alignment requirements for call-entered functions and jump-entered opcode handlers, alongside special rules for synchronization, error handling and preservation of interpreter state.&#x20;

[image](https://www.google.com/s2/favicons?domain=https://raw.githubusercontent.com\&sz=32)

raw\.githubusercontent.com+2



**A significant portion of the assembly language I would design is already trying to emerge organically from apython's macros, comments and linter.**

Rather than continually expanding that project-specific infrastructure, we could promote the underlying concepts into a general-purpose assembly language.

## **2. Prior art: who has experimented with better assembly languages?**

There is some surprisingly good research here. Several projects have independently discovered pieces of what I would want.

| Project or research                                                                                                                                      | Interesting innovation                                                         | Relevance      |
| -------------------------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------ | -------------- |
| [Jasmin](https://jasmin-lang.readthedocs.io/en/stable/?utm_source=chatgpt.com)                                                                           | Named register variables, structured control flow, explicit storage allocation | Extremely high |
| [Typed Assembly Language (TAL)](https://www.cs.cornell.edu/talc/?utm_source=chatgpt.com)                                                                 | Static type checking of assembly programs                                      | Extremely high |
| [Vale](https://github.com/project-everest/vale?utm_source=chatgpt.com)                                                                                   | Formal verification of high-performance assembly                               | Very high      |
| [Linux objtool](https://github.com/torvalds/linux/blob/master/tools/objtool/Documentation/objtool.txt?utm_source=chatgpt.com)                            | Static control-flow and stack validation                                       | Very high      |
| [eBPF verifier](https://docs.kernel.org/bpf/verifier.html?utm_source=chatgpt.com)                                                                        | Register state, pointer types, range and reference tracking                    | Very high      |
| [High Level Assembly (HLA)](https://www.randallhyde.com/AssemblyLanguage/HighLevelAsm/HLADoc/HLARef/TOC_html/HLAReferenceTOC.htm?utm_source=chatgpt.com) | Higher-level syntax, procedures, control structures                            | High           |
| [PeachPy](https://github.com/Maratyszcza/PeachPy?utm_source=chatgpt.com)                                                                                 | Symbolic registers and automatic ABI handling                                  | High           |
| [avo](https://github.com/mmcloughlin/avo?utm_source=chatgpt.com)                                                                                         | Assembly generation using virtual registers                                    | High           |
| [MASM](https://learn.microsoft.com/en-us/cpp/assembler/masm/directives-reference?utm_source=chatgpt.com)                                                 | Procedures, structured types and control flow                                  | High           |
| [FASMG](https://flatassembler.net/?utm_source=chatgpt.com)                                                                                               | Extremely extensible assembly metaprogramming                                  | Medium–high    |
| [C--](https://www.microsoft.com/en-us/research/publication/c-a-portable-assembly-language/?utm_source=chatgpt.com)                                       | Low-level language designed as a compiler target                               | Medium         |

### **Jasmin is particularly interesting**

Of all the projects I researched, **Jasmin is philosophically closest to what I would advocate.**

It explicitly distinguishes between variables stored in registers and variables stored on the stack. Its register allocator does not silently spill register variables into memory; the programmer must explicitly arrange that storage. It combines structured programming with architecture-specific instructions and is designed to produce predictable assembly.&#x20;

[image](https://www.google.com/s2/favicons?domain=https://jasmin-lang.readthedocs.io\&sz=32)

Jasmin documentation+2



That is an important philosophical distinction from C or Rust.

### **Typed Assembly Language was ahead of its time**

Greg Morrisett and colleagues published *From System F to Typed Assembly Language* in 1998.

Their work demonstrated that static typing could be extended down to the assembly level without substantially restricting register allocation, instruction selection or scheduling. Subsequent research extended this approach to stack allocation, objects and other abstractions.&#x20;

[image](https://www.google.com/s2/favicons?domain=https://doi.org\&sz=32)

doi.org+2



I would combine that research with a more approachable, NASM-like surface syntax.

### **Linux already demonstrates the value of assembly verification**

The Linux kernel's objtool analyzes machine code and follows control-flow paths to validate stack state and support reliable unwinding.

Meanwhile, the eBPF verifier tracks initialized registers, pointer types, scalar ranges, stack state and resource lifetimes. Neither is quite the language I envision, but both demonstrate that sophisticated low-level static analysis is practical.&#x20;

[image](https://www.google.com/s2/favicons?domain=https://github.com\&sz=32)

GitHub+2



Vale goes even further, supporting formal verification of optimized cryptographic assembly used by Project Everest.&#x20;

[image](https://www.google.com/s2/favicons?domain=https://www.microsoft.com\&sz=32)

microsoft.com+1



The opportunity is to bring these ideas together in a language designed for ordinary, large-scale assembly programming, rather than primarily cryptography, compiler output or kernel verification.

## **3. Ranked list of proposed assembly language improvements**

I've ranked these by their potential to improve productivity, correctness, readability and maintainability in a large assembly-language codebase such as apython.

Implementation complexity is relative to building a frontend on top of NASM.

Overall engineering value — subjective assessment

1\.

Named, scoped registers

100

2\.

Typed structures and memory operands

99

3\.

Function signatures and calling conventions

98

4\.

Automatic stack frame management

96

5\.

Register lifetime verification

95

6\.

CPU flag tracking

92

7\.

Structured control flow

90

8\.

Mandatory error handling

89

9\.

Optional register allocation

88

10\.

Resource ownership and lifetimes

85

11\.

Instruction pattern collapsing

83

12\.

Typed aggregate initialization

82

13\.

Custom execution contexts

80

14\.

Tagged unions and refinement types

78

15\.

Concurrency and lock verification

76

16\.

Semantic macros and compile-time language

74

17\.

Performance contracts

72

18\.

Formal verification and assertions

68

All the proposed syntax below is hypothetical, rather than syntax that NASM currently supports.

### **#1. Named, lexically scoped registers**

Engineering value: Exceptional · Complexity: Low–medium

This would be my first addition to NASM.

Traditional assembly forces programmers to mentally maintain a mapping between physical registers and their current semantic meaning.

Consider typical NASM:

```
mov rbx, rdi             ; rbx = object
mov r12, [rbx + PyObject.ob_type]
mov r13, [r12 + PyTypeObject.tp_call]
test r13, r13
jz .error
```

Proposed NASM++:

```
reg object   = rbx
reg type     = r12
reg callable = r13

mov object, rdi
mov type, [object + PyObject.ob_type]
mov callable, [type + PyTypeObject.tp_call]
test callable, callable
jz .error
```

Physical registers remain explicitly selected by the programmer.

But now we can go further:

```
scope {
    reg counter = rcx
    reg cursor  = rsi

    ; work with counter and cursor
}

scope {
    reg length = rcx
    reg source = rsi

    ; same registers, different purpose
}
```

The assembler understands when a binding begins and ends. It rejects accidentally overlapping bindings to the same physical register unless explicitly permitted.

Register aliases should also understand subregisters:

```
reg count: u64 = rax

mov count.u32, 10       ; eax
mov count.u8, 20        ; al
```

NASM can approximate simple aliases with `%define`, but textual substitution does not provide lifetime, subregister or collision analysis.

**Assembly's greatest readability problem is not its instruction mnemonics. It is the lack of meaningful variable names.**

Fix that first.

### **#2. Typed structures and memory operands**

Engineering value: Exceptional · Complexity: Medium

NASM's structure support is useful, but fundamentally it generates symbolic offsets. It does not create a full semantic type system.&#x20;

[image](https://www.google.com/s2/favicons?domain=https://www.nasm.us\&sz=32)

The Netwide Assembler+1



Consider a simplified representation of apython's current object header:

```
struc PyObject
    .ob_ref_local:  resd 1
    .ob_ref_shared: resd 1
    .ob_tid:        resd 1
    .ob_mutex:      resd 1
    .ob_type:       resq 1
endstruc
```

This is a good start. However, NASM accepts instructions that read eight bytes from a four-byte field. Your project explicitly implements a linter to detect some of these cases.&#x20;

[image](https://www.google.com/s2/favicons?domain=https://raw.githubusercontent.com\&sz=32)

raw\.githubusercontent.com+1



I would replace this with genuinely typed structures:

```
struct PyObject layout(explicit) {
    ob_ref_local:  u32               @ 0
    ob_ref_shared: atomic<u32>       @ 4
    ob_tid:        u32               @ 8
    ob_mutex:      Futex32           @ 12
    ob_type:       ptr<PyTypeObject> @ 16
}

static_assert sizeof(PyObject) == 24
```

Then:

```
reg object: ptr<PyObject> = rdi

mov eax, [object.ob_ref_local]   ; OK
mov rax, [object.ob_ref_local]   ; ERROR
```

The assembler understands that the field is 32 bits wide.

Other possibilities include:

```
struct PyVarObject {
    base: PyObject
    ob_size: i64
}

struct PyTupleObject {
    base: PyVarObject
    items: Value[]
}
```

Support nested structures, unions, enums, alignment, packed structures, flexible arrays and explicit field layouts.

This should also enable compile-time type checking of pointer assignments and indirect calls through function pointers.

No runtime machinery is necessary.

### **#3. First-class functions, signatures and calling conventions**

Engineering value: Exceptional · Complexity: Medium

A function should be a language construct, not a label surrounded by macros.

The current apython `DEF_FUNC` machinery generates function symbols, sizes and standard prologues.&#x20;

[image](https://www.google.com/s2/favicons?domain=https://raw.githubusercontent.com\&sz=32)

raw\.githubusercontent.com



I would make the assembler understand this directly.

```
pub fn object_lookup(
    object: ptr<PyObject> @ rdi,
    name: ptr<PyString> @ rsi
) -> ptr<PyObject> @ rax
    abi(sysv64)
{
    ; actual assembly instructions
    ret
}
```

A declaration should be able to describe argument registers, return registers, clobbers, preserved registers, ABI, entry mechanism and visibility.

External functions would have signatures too:

```
extern fn malloc(size: usize) -> ptr<void>
    abi(sysv64)

extern fn free(p: ptr<void>)
    abi(sysv64)
```

Optionally, calls could include arguments:

```
call malloc(128)
```

Expanding into:

```
mov edi, 128
call malloc
```

More interestingly:

```
call object_lookup(rsi, rdi)
```

The assembler knows the argument registers must be exchanged and can resolve the parallel register assignment without destroying an argument.

MASM had related procedure and invocation features decades ago, although Microsoft's documented `INVOKE` directive is limited to 32-bit MASM.&#x20;

[image](https://www.google.com/s2/favicons?domain=https://learn.microsoft.com\&sz=32)

Microsoft Learn+2



I would make the enhanced call syntax optional. Raw `call` must remain available, with its original machine-level semantics.

### **#4. Automatic, named stack frame management**

Engineering value: Exceptional · Complexity: Medium

Manually calculating stack offsets is an absurd activity for humans to continue performing.

NASM:

```
FR_OBJECT equ 8
FR_NAME   equ 16
FR_COUNT  equ 24
FR_SIZE   equ 32

DEF_FUNC lookup, FR_SIZE
    mov [rbp - FR_OBJECT], rdi
    mov [rbp - FR_NAME], rsi
```

NASM++:

```
fn lookup() abi(sysv64) frame(auto) {
    local object: ptr<PyObject>
    local name:   ptr<PyString>
    local count:  u64

    mov [object], rdi
    mov [name], rsi

    ; ...

    return
}
```

The assembler computes offsets, required alignment and total frame size. It emits the explicitly requested prologue and epilogue.

However, I would go beyond mere stack allocation and maintain a compile-time model of the stack across every control-flow path.

```
push rbx
test rax, rax
jz .done
pop rbx

.done:
ret
```

The assembler rejects this because the two paths arriving at `.done` have inconsistent stack states.

The assembler performs control-flow analysis before generating machine code.

The same analysis verifies stack alignment at calls, callee-saved register restoration, tail-call validity and the initialization of stack variables.

As a bonus, the assembler could generate DWARF unwind metadata from its existing knowledge of the stack.

### **#5. Register lifetime and clobber verification**

Engineering value: Exceptional · Complexity: Medium–high

This is probably the single most valuable *correctness* improvement after stack verification.

Consider:

```
reg object = rdi
reg length = rcx

mov length, [object.size]
call malloc
add length, 1
```

The assembler reports:

```
error: use of invalidated register binding 'length'

  mov length, [object.size]
      ------ value established here

  call malloc
       ------ may clobber rcx

  add length, 1
      ------ value no longer valid
```

This is particularly relevant to apython because even innocent-looking reference-counting macros can conditionally invoke another function.

Your `DECREF_REG` implementation, for example, can enter a slow path that clobbers caller-saved registers.&#x20;

[image](https://www.google.com/s2/favicons?domain=https://raw.githubusercontent.com\&sz=32)

raw\.githubusercontent.com



The assembler should understand this through explicit effects:

```
macro DECREF_REG(object: register)
    clobbers(caller_saved)
{
    ; implementation
}
```

It should verify use-before-initialization, use-after-clobber, register alias collisions, accidental destruction of live values and violations of declared register-preservation contracts.

Unlike automatic register allocation, this does not require the assembler to change any instructions whatsoever.

### **#6. CPU flags as first-class, tracked values**

Engineering value: Very high · Complexity: Medium–high

This is an idea I find particularly appealing.

On x86, CPU flags constitute an implicit register dependency that is invisible in the operand syntax.

Consider:

```
cmp rax, rbx
add rcx, 8
je .equal
```

Was `je` intended to test the comparison or the addition?

A better assembly language could introduce symbolic bindings for flags:

```
cmp rax, rbx -> comparison
add rcx, 8

je comparison, .equal
```

Assembly error: the `add` instruction overwrote the relevant flags before their intended use.

The annotation generates no additional instructions.

Other examples:

```
add rax, rbx -> sum_flags
jo sum_flags, .overflow
jc sum_flags, .carry
```

Or:

```
cmp rax, rbx -> comparison
cmovl comparison, rdx, rcx
```

The assembler would model individual flag bits, not merely treat RFLAGS as a single indivisible value. This matters for instructions such as `inc`, which preserves CF, and for instructions that leave specific flags undefined.

Beyond correctness, this could help programmers understand instruction dependencies and make better scheduling decisions.

### **#7. Structured control flow without hiding the CPU**

Engineering value: Very high · Complexity: Low–medium

Traditional assembly contains far too much control-flow scaffolding.

```
test rax, rax
jz .skip

mov rdi, rax
call object_free

.skip:
```

A better syntax:

```
if rax != 0 {
    mov rdi, rax
    call object_free
}
```

Or a loop:

```
while rcx != 0 {
    mov byte [rdi], 0
    inc rdi
    dec rcx
}
```

MASM and HLA have explored structured control flow for decades.&#x20;

[image](https://www.google.com/s2/favicons?domain=https://www.pcjs.org\&sz=32)

PCjs Machines+1



However, I would impose a restriction: conditions must have predictable, documented instruction-lowering rules. Arbitrarily complicated expressions requiring hidden temporary registers should be disallowed.

Advanced forms might permit explicit branch layout:

```
if rax == 0 unlikely {
    jmp .error
}

if carry {
    ; consumes existing CF
}
```

Signed and unsigned comparisons should also be unambiguous:

```
if eax <s ebx {
    ; signed comparison
}

if eax <u ebx {
    ; unsigned comparison
}
```

Raw branches, labels, computed jumps and irreducible control flow remain legal.

The purpose is to eliminate unnecessary labels, not to impose structured programming on every algorithm.

### **#8. Mandatory error-return handling**

Engineering value: Very high · Complexity: Medium

Borrow Rust's `#[must_use]` concept and apply it to assembly.

Your current apython linter detects some unchecked error-return values using function documentation and proximity to error-checking instructions.&#x20;

[image](https://www.google.com/s2/favicons?domain=https://raw.githubusercontent.com\&sz=32)

raw\.githubusercontent.com+1



The assembler should understand failure conventions directly.

```
extern fn ap_malloc(size: usize)
    -> ptr<void> @ rax
    fails(rax == 0)
    must_check
```

Then:

```
call ap_malloc(256)
mov [rax], rbx
```

Assembly error: the potentially null result has not been checked.

The ordinary assembly pattern remains valid:

```
call ap_malloc
test rax, rax
jz .error

mov [rax], rbx
```

Or we could collapse it:

```
call ap_malloc(256) else .error
mov [rax], rbx
```

Other conventions could include:

```
fails(rax <s 0)
fails(carry)
fails(rax == -1)
fails(rax == 0 && exception_pending)
```

The last example requires an explicit, lowerable predicate or an external contract.

An intentional decision to ignore a failure should be visible:

```
ignore_result call flush_cache
```

This would be especially useful for operating systems, database engines, interpreters and other systems with extensive error handling.

### **#9. Optional symbolic register allocation**

Engineering value: Very high · Complexity: High

Take named registers one step further.

Instead of:

```
reg object = rbx
reg index  = r12
reg size   = r13
```

Allow:

```
reg object: ptr<PyObject> = auto
reg index: u64 = auto
reg size: u64 = auto
```

The assembler allocates physical registers according to variable lifetimes and instruction constraints.

However, I would adopt **Jasmin's no-implicit-spilling philosophy**.&#x20;

[image](https://www.google.com/s2/favicons?domain=https://jasmin-lang.readthedocs.io\&sz=32)

Jasmin documentation+1



If registers are exhausted, compilation fails rather than quietly introducing memory traffic.

```
error: cannot allocate register 'temporary'

All permitted GPRs are live at this location.
```

Programmers can constrain allocation:

```
reg object = auto(callee_saved)
reg index  = auto(caller_saved)
reg result = rax
reg temp   = auto(exclude: rax, rdx)
```

This is an important middle ground between traditional assembly and a high-level compiler.

For particularly critical routines, every register can remain manually assigned. For thousands of ordinary functions, symbolic allocation could substantially reduce development effort.

### **#10. Resource ownership and lifetime checking**

Engineering value: Very high · Complexity: High

Imagine a primitive version of Rust's ownership system, adapted to assembly.

```
extern fn object_new()
    -> owned<PyObject> @ rax

extern fn object_decref(
    object: consume<PyObject> @ rdi
)
```

The assembler understands that `object_new` returns an owned reference and `object_decref` consumes one.

```
call object_new -> object

; use object

call object_decref(object)

mov eax, [object.ob_ref_local]  ; ERROR
```

Similarly, returning from a function while an owned resource remains unaccounted for produces an error.

Resource types could include heap allocations, reference-counted objects, file descriptors, sockets, locks, memory mappings and kernel references.

Crucially, I would **not** introduce mandatory automatic destructors or a full Rust-style borrow checker in the first implementation.

Instead, start with simple linear resource obligations that must be explicitly consumed, returned or transferred on every exit path.

The eBPF verifier's reference tracking provides relevant precedent for this approach.&#x20;

[image](https://www.google.com/s2/favicons?domain=https://www.kernel.org\&sz=32)

The Linux Kernel documentation+1



### **#11. Collapse common instruction patterns into semantic operations**

Engineering value: High · Complexity: Medium

Here we can have some fun with syntax.

Introduce a collection of explicitly defined assembly-level pseudo-instructions.

| Proposed syntax                   | Possible expansion              |
| --------------------------------- | ------------------------------- |
| `zero rax`                        | `xor eax, eax`                  |
| `zero.noflags rax`                | `mov eax, 0`                    |
| `br.zero rax, .done`              | `test rax, rax` / `jz .done`    |
| `br.eq rax, rbx, .done`           | `cmp rax, rbx` / `je .done`     |
| `add.checked rax, rbx, .overflow` | `add rax, rbx` / `jo .overflow` |
| `load.zx rax, [field:u8]`         | `movzx eax, byte [field]`       |
| `save rbx, r12`                   | Two pushes                      |
| `restore rbx, r12`                | Two pops in reverse order       |
| `swap rax, rbx`                   | `xchg rax, rbx`                 |

This gives the programmer an escape from x86's historical encoding quirks without surrendering control.

For example:

```
xor eax, eax
```

A programmer knows this zeroes the entire 64-bit RAX register because of x86-64's subregister semantics. But that is an unnecessarily indirect way of expressing the intent.

```
zero rax
```

Communicates it immediately.

I would also experiment with optional algebraic notation for individual instructions:

```
rax = rbx
rax += rcx
rax = &[rdi + rsi*8 + 16]
eax = zero_extend([rdi]:u8)
```

These are not general-purpose expressions. Each has a constrained mapping to one instruction or a documented instruction sequence.

I would keep traditional NASM mnemonics as the primary syntax, but welcome this alternative.

### **#12. Typed aggregate initialization**

Engineering value: High · Complexity: Low–medium

One of the more unpleasant tasks in large assembly projects is statically initializing large structures.

Imagine a Python type object containing dozens of fields and function pointers. Traditional positional initialization is fragile when a field is added or removed.

NASM already supports `ISTRUC`, `AT` and `IEND`.&#x20;

[image](https://www.google.com/s2/favicons?domain=https://www.nasm.us\&sz=32)

The Netwide Assembler



However, I would expand this into a concise, strongly typed, designated initializer syntax:

```
static str_type: PyTypeObject = {
    ob_type:    &type_type,
    tp_name:    &str_name,
    tp_repr:    &str_repr,
    tp_hash:    &str_hash,
    tp_call:    null,
    tp_flags:   TYPE_DEFAULT,
    ..zero
}
```

The assembler would verify that field names exist, values fit their declared types, function pointers have compatible signatures, fields do not overlap and required fields are initialized.

The same capability could support checked dispatch tables:

```
static dispatch: [handler<VmContext>; 256] = {
    OP_LOAD_CONST:  &op_load_const,
    OP_RETURN:      &op_return,
    OP_BINARY_OP:   &op_binary_op,
    ..&op_invalid
}
```

This eliminates an entire class of offset and table-layout bugs.

### **#13. Custom execution contexts and register conventions**

Engineering value: High · Complexity: Medium–high

This is one of the most interesting ideas specifically for apython.

Your interpreter uses a special execution environment with pinned registers, jump-entered handlers and a shared dispatch loop.

The current style guide specifies RBX as the instruction pointer, R12 as the frame, R13 as the value stack pointer and R15 as the thread-state pointer.&#x20;

[image](https://www.google.com/s2/favicons?domain=https://raw.githubusercontent.com\&sz=32)

raw\.githubusercontent.com



Instead of repeating this convention in comments across files, declare it as a language construct:

```
context PythonVM {
    entry: jump
    stack_alignment: 16

    pinned ip:     ptr<u8>         @ rbx
    pinned frame:  ptr<PyFrame>    @ r12
    pinned vsp:    ptr<Value>      @ r13
    pinned thread: ptr<ThreadState> @ r15

    input arg: u32 @ ecx

    scratch: rax, rcx, rdx, rsi, rdi,
             r8, r9, r10, r11

    exit: dispatch, raise, vm_return
}
```

Now individual handlers inherit the environment:

```
handler op_load_const in PythonVM {
    ; ip, frame, vsp, thread and arg
    ; are already defined and typed

    ; ...

    dispatch
}
```

The assembler verifies that the handler preserves the context's required state and exits through a permitted mechanism.

This could be generalized to operating system interrupt handlers, coroutine contexts, JIT-generated code, context switches, RPC stubs and private calling conventions.

Custom conventions should be first-class citizens rather than exceptions to the C ABI.

### **#14. Tagged unions, bitfields and refinement types**

Engineering value: High · Complexity: Medium–high

Assembly is particularly good at bit-level manipulation, yet most assemblers are surprisingly poor at representing the *meaning* of those bits.

Consider a hypothetical tagged value:

```
bitstruct Value: u64 {
    payload: bits<60> @ 0
    tag:     bits<4>  @ 60
}
```

The assembler should automatically provide constants for field masks, shifts and widths.

```
mov rax, Value.payload.mask
shr rbx, Value.tag.shift
```

More interestingly:

```
match value.tag {
    TAG_INT => .integer
    TAG_PTR => .pointer
    TAG_FLOAT => .floating
    else => .invalid
}
```

At each destination, the static analyzer understands which tag has been established by the branch.

It might then prevent treating an integer payload as a pointer without an explicit conversion.

This is a restricted form of **refinement typing**: the type system learns facts about values as the programmer tests them.

Interpreters, network stacks, filesystem drivers, hardware device drivers and instruction decoders would all benefit.

### **#15. Concurrency, atomicity and lock verification**

Engineering value: High · Complexity: High

One of the more adventurous directions.

A structure could declare that specific fields require atomic access or protection by a particular lock:

```
struct Container {
    mutex: Futex32
    refcount: atomic<u32>

    guarded(mutex) {
        length: u64
        items: ptr<Value>
    }
}
```

Then:

```
mov rax, [container.length]
```

Assembly error in a checked context: the required lock has not been acquired.

```
call mutex_lock(&container.mutex)

mov rax, [container.length]

call mutex_unlock(&container.mutex)
```

The assembler tracks lock acquisition and release across control-flow paths.

Another extension:

```
atomic.add [object.refcount], 1
```

Explicitly lowers to a suitable locked operation on x86-64.

Potential protections include detecting unreleased locks, double unlocks, calls to blocking functions while holding leaf locks, and violations of declared lock-ordering rules.

Your free-threaded Python implementation would make a fascinating real-world test case for these capabilities.

This would not prove the absence of all data races. Aliasing, external code and complex synchronization protocols remain difficult. It would enforce the particular synchronization contracts expressed in the program.

### **#16. Semantic macros and a real compile-time language**

Engineering value: High · Complexity: Medium–high

NASM's macro system is already extremely powerful, with conditional assembly, local labels, recursion-related machinery and context management.&#x20;

[image](https://www.google.com/s2/favicons?domain=https://www.nasm.us\&sz=32)

The Netwide Assembler



FASMG pushes macro-based extensibility even further.&#x20;

[image](https://www.google.com/s2/favicons?domain=https://wiki.osdev.org\&sz=32)

OSDev Wiki



However, I would prefer macros that operate on structured instructions, types and operands rather than primarily on tokens.

```
macro increment<T: integer>(
    destination: writable_operand<T>
) clobbers(flags) {
    add destination, 1
}
```

A modern compile-time language should be able to inspect register classes, operand types, structure layouts, alignment, function signatures, instruction effects and target CPU features.

```
comptime for field in fields(PyObject) {
    emit_field_metadata(
        field.name,
        field.offset,
        field.size
    )
}
```

This is inspired by Zig-style compile-time programming and Rust's typed language abstractions.

It would enable domain-specific extensions without hardcoding Python, operating system or database concepts into the assembler itself.

For example, apython could implement its own checked `VPUSH`, `VPOP`, reference-counting and dispatch operations as libraries.

### **#17. Performance contracts and assembler diagnostics**

Engineering value: High · Complexity: Medium–high

The assembler understands every instruction being emitted. Why not make use of that knowledge?

```
fn hash_block() {
    region hot {
        require no_calls
        require no_stack_access
        require max_code_size(128)

        ; ...
    }
}
```

Violating these requirements produces an assembly error.

Another example:

```
region critical {
    require preserve_flags
    require max_instructions(8)

    ; ...
}
```

The assembler could optionally issue microarchitecture-specific diagnostics about:

- Unnecessary REX prefixes or large immediate encodings.
- Avoidable register dependency chains.
- Potential partial-register hazards.
- Missed macro-fusion opportunities.
- Expensive instructions in hot loops.
- Accidental stack traffic.
- Redundant register-to-register moves.
- Vector instruction transition penalties.

It could emit an assembly report containing code size, instruction counts, estimated micro-op counts, register pressure and possible execution-port bottlenecks.

These estimates would need a specific CPU model. They are not substitutes for real measurements.

The important design choice is that the assembler should **advise, not silently optimize**, unless the programmer requests a transformation.

### **#18. Compile-time assertions and optional formal verification**

Engineering value: High potential · Complexity: Very high

Finally, borrow ideas from Vale and formal verification research.

```
fn copy_bytes(
    dst: ptr<u8> @ rdi,
    src: ptr<u8> @ rsi,
    len: usize @ rcx
)
    requires writable(dst, len)
    requires readable(src, len)
    requires non_overlapping(dst, src, len)
    ensures memory_equal(dst, old(src), len)
{
    cld
    rep movsb
}
```

These contracts could operate at several levels:

| Verification level | Behavior                                               |
| ------------------ | ------------------------------------------------------ |
| Documentation      | Display contracts in generated documentation           |
| Static analysis    | Check properties that can be automatically established |
| Debug assertions   | Emit explicitly requested runtime checks               |
| Formal proof       | Prove contracts using an external verification engine  |

I would not require every programmer to become a formal methods expert.

But a language that allows programmers to progressively strengthen the guarantees around a particularly sensitive function would be valuable.

Vale demonstrates that this is possible even for sophisticated, performance-critical assembly.&#x20;

[image](https://www.google.com/s2/favicons?domain=https://www.microsoft.com\&sz=32)

microsoft.com



## **4. What would a complete function look like?**

Here's a hypothetical example combining several of the proposed features.

### **Traditional NASM**

A function that calls an allocator, initializes a small object and returns a pointer:

```
global item_new
extern malloc

ITEM_VALUE equ 0
ITEM_FLAGS equ 8
ITEM_SIZE  equ 16

section .text

item_new:
    push rbp
    mov rbp, rsp
    sub rsp, 16

    mov [rbp - 8], rdi

    mov edi, ITEM_SIZE
    call malloc
    test rax, rax
    jz .error

    mov rcx, [rbp - 8]
    mov [rax + ITEM_VALUE], rcx
    mov qword [rax + ITEM_FLAGS], 0

    leave
    ret

.error:
    xor eax, eax
    leave
    ret
```

### **Proposed NASM++**

```
struct Item {
    value: u64
    flags: u64
}

extern fn malloc(size: usize)
    -> ptr<void> @ rax
    abi(sysv64)
    fails(rax == 0)

pub fn item_new(value: u64 @ rdi)
    -> ptr<Item> @ rax
    abi(sysv64)
    frame(auto)
{
    local saved_value: u64

    mov [saved_value], value

    call malloc(sizeof(Item)) else .error
    reg item: ptr<Item> = rax

    mov rcx, [saved_value]
    mov [item.value], rcx
    mov [item.flags], 0

    return

.error:
    zero rax
    return
}
```

The second example remains recognizably assembly language.

We still select the instructions. We know which registers are used. We explicitly store a value on the stack because it must survive a call.

But we no longer manually calculate structure offsets, stack offsets, frame sizes, operand widths or error-checking sequences.

And the assembler understands enough about the function to catch mistakes.

## **5. Some stranger ideas worth exploring**

Beyond the practical ranked improvements, I would investigate several more experimental possibilities.

**Instruction-level SSA**

Allow programmers to refer to different generations of the same register value. Writing `rax` creates a new value identity, allowing the assembler to distinguish a current value from an accidentally overwritten previous value.

**Register borrowing**

Temporarily lend a register to an inner scope, explicitly choosing whether the old value may be destroyed or must be preserved. This could help when integrating complex macros into register-constrained functions.

**Reversible instruction blocks**

Declare a block of reversible operations and have the assembler generate the inverse sequence. Particularly interesting for context manipulation, register permutations and certain mathematical algorithms.

**Instruction-sequence search**

An explicit `synthesize` directive asks a compile-time superoptimizer to find a short instruction sequence satisfying a small mathematical specification, with constraints on registers, flags, code size and permitted instructions.

**Virtual machine stack types**

Allow programmers to declare an abstract operand stack independently of the hardware stack. The assembler verifies that interpreter handlers consume and produce the correct number and types of values.

```
handler op_binary_add
    vm_stack(Value, Value -> Value)
{
    ; ...
}
```

**Memory address-space types**

Distinguish physical addresses, virtual addresses, MMIO addresses, thread-local pointers and ordinary pointers at assembly time. Especially useful for OS development.

**Multi-version assembly functions**

Declare multiple implementations of a function for different CPU capabilities, with common signatures and automatically generated, explicitly requested dispatch machinery.

**Hot and cold control-flow layout**

Let the programmer organize code logically while explicitly requesting that infrequently executed error paths be placed away from the hot instruction stream.

**Unit-tested macros**

Compile-time tests instantiate macros with multiple register combinations and verify emitted instructions, register clobbers, stack effects and encoding sizes.

The virtual machine stack type system might be particularly powerful for apython. It could catch entire categories of interpreter bugs without understanding Python itself.

## **6. Where does assembly end and a high-level language begin?**

I think this is the most important design decision.

NASM++ occupies the space between traditional assemblers and optimizing systems-language compilers.

The dividing line should not be how sophisticated the syntax is.

It should be **who controls the generated machine code.**

| Capability                  | NASM    | NASM++                        | Rust / C         |
| --------------------------- | ------- | ----------------------------- | ---------------- |
| Physical register selection | Manual  | Manual or optional allocation | Mostly automatic |
| Instruction selection       | Manual  | Manual or explicit sugar      | Automatic        |
| Type checking               | Limited | Extensive in checked code     | Extensive        |
| Stack management            | Manual  | Optional automation           | Automatic        |
| Control-flow analysis       | Limited | Extensive                     | Extensive        |
| Ownership verification      | No      | Optional                      | Rust: yes        |
| Hidden register spills      | No      | No                            | Possible         |
| Automatic optimization      | Limited | Opt-in                        | Yes              |
| Exact instruction control   | Yes     | Yes                           | Generally no     |

I would vigorously resist introducing hidden allocations, automatic spills, arbitrary expression evaluation, invisible function calls and implicit runtime machinery.

Those are perfectly legitimate features of higher-level languages, but introducing them here would undermine the reason for writing assembly in the first place.

## **7. How I would implement this project**

Given your experience with compiler construction and Rust, I would initially build a **new Rust frontend that translates extended assembly into ordinary NASM source code**, rather than forking NASM or implementing another x86 instruction encoder.&#x20;

This allows NASM to continue doing what it does very well: instruction encoding, relocations, object files, symbol resolution and branch relaxation.

The new frontend concentrates on the actual innovation.

One architectural caveat is important: the analysis engine must understand the effects of macro expansions and lowered instructions. Merely validating the source text and then passing opaque macros to NASM would leave significant holes in the safety guarantees.

### **Suggested development roadmap**

| Phase | Capabilities                                                             | Value                              |
| ----- | ------------------------------------------------------------------------ | ---------------------------------- |
| 1     | Scoped register aliases, typed structures, named stack slots             | Immediate readability improvements |
| 2     | Function signatures, ABI contracts, stack verification                   | Major correctness improvements     |
| 3     | Register lifetime analysis, flag tracking, error-return checks           | Powerful static safety             |
| 4     | Structured control flow, typed calls, pseudo-instructions                | Significant source compression     |
| 5     | Custom execution contexts, optional register allocation, semantic macros | Large-scale assembly development   |
| 6     | Ownership, refinement types, concurrency contracts                       | Advanced safety                    |
| 7     | Formal verification, performance analysis, instruction synthesis         | Experimental research              |

I would use apython as the flagship reference customer and regression suite.

### **How to measure success**

The project should have concrete, measurable goals, not merely claim that the syntax is nicer.

| Metric                        | Proposed target                                          |
| ----------------------------- | -------------------------------------------------------- |
| Ordinary NASM compatibility   | Existing files supported in legacy/pass-through mode     |
| Source size reduction         | 20–40% for representative migrated modules               |
| Annotation-only changes       | Identical generated instruction bytes and relocations    |
| Runtime dependencies          | Zero                                                     |
| Performance regressions       | None attributable to static protections                  |
| Stack and ABI violation tests | All supported, deliberately injected violations rejected |
| Assembly transparency         | Readable lowered NASM output                             |
| apython compatibility         | No regressions in its existing test suites               |

The source reduction figure is an engineering target, not a measured result.

## **8. My favorite idea: a borrow checker for the CPU**

There is a larger intellectual idea hiding in all this.

Rust made programmers think differently about memory ownership.

A better assembly language could make programmers think differently about **machine-state ownership**.

Consider the resources available to an assembly programmer:

- Registers.
- CPU flags.
- Hardware stack slots.
- SIMD registers.
- Memory regions.
- Locks.
- Reference-counted objects.
- Execution contexts.

All these resources have lifetimes. All can be initialized, consumed, borrowed, overwritten, invalidated or transferred between functions.

Traditional assembly language understands almost none of that.

The CPU simply executes instructions.

But the assembler could understand it all.

Imagine an assembly language where the programmer retains complete authority over every machine instruction, yet the assembler provides a compile-time explanation whenever a register value is accidentally destroyed, a stack frame is corrupted, an error return is ignored or a resource is leaked.

That is potentially a much bigger advancement than syntactic sugar for `if` statements.

## **9. Final recommendation**

If I were creating this project, I would describe it as:

> **A strongly typed, statically verified, zero-overhead assembly language, built on NASM syntax, providing modern programming abstractions without sacrificing direct control of the CPU.**

The three pillars would be **named registers, typed machine state and static verification**.

Structured control flow, automatic stack layout, optional register allocation and semantic macros would make it pleasant to write. Static verification would make it pleasant to maintain.

My research covered NASM's language documentation and repository, apython's current style and architecture documentation, representative implementation files including its object layouts, macro infrastructure, interpreter loop and linter, and the academic and experimental projects cited above. Some repository directory listings were inaccessible, so this was a representative source study rather than an exhaustive audit. I have not implemented or benchmarked the proposed syntax, and the rankings reflect engineering judgment.

I think apython is an unusually good testbed for this experiment. Most experimental assembly languages demonstrate themselves by writing a cryptographic routine or a small mathematical kernel.

You could demonstrate the concept by implementing an entire Python interpreter and compiler.

**That would be a much more compelling demonstration that assembly language itself can be modernized into a practical, professional language for large-scale software engineering.**

