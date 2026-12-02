// Realistic multi-module x86-64 interpreter/runtime kernel exercising Phases 1-6:
// semantic import, structs/atomics/locks, bitstructs, enums, static tables,
// auto regalloc, hygienic macros, comptime if/for, match, loop/break, ownership,
// flag tracking, algebraic sugar, and opt-in optimize blocks.

import "vm_interp_defs.aw"

extern fn vm_lock() abi(sysv64) acquires(mutex)
extern fn vm_unlock() abi(sysv64) releases(mutex)
extern fn vm_alloc_obj() -> owned<VmObj> @ rax abi(sysv64) fails(rax == 0) must_check
extern fn vm_free_obj(o: consume<VmObj> @ rdi) abi(sysv64)

pub static vm_constants: [u64 : 2] = {
    0: VM_MAGIC,
    1: TaggedVal.tag.shift,
}

pub fn vm_exec_op(obj: ptr<VmObj> @ rdi, op: u64 @ rsi, operand: i64 @ rdx)
    -> i64 @ rax
    abi(sysv64)
    frame(auto)
{
    local saved_obj: ptr<VmObj>
    local saved_op:  u64
    local saved_val: i64
    local result:    i64

    mov [saved_obj], obj
    mov [saved_op], op
    mov [saved_val], operand

    // Atomic refcount increment on atomic<u32> field
    atomic.add [obj.refcount], 1

    // Acquire mutex before touching guarded(mutex) field `accum`
    call vm_lock()

    mov obj, [saved_obj]
    reg cur: i64 = auto(caller_saved, exclude: rax, rdi, rsi, rdx)
    reg code: u64 = auto(caller_saved, exclude: rax, rdi, rsi, rdx)
    reg arg: i64 = auto(caller_saved, exclude: rax, rdi, rsi, rdx)

    mov cur, [obj.accum]
    mov code, [saved_op]
    mov arg, [saved_val]

    match code {
        OP_ADD => {
            cur += arg
        }
        OP_SUB => {
            cur -= arg
        }
        OP_DOUBLE => {
            add cur, cur
        }
        else => {
            ADD_ONE cur
        }
    }

    mov [obj.accum], cur
    mov [result], cur

    call vm_unlock()

    optimize {
        mov rax, [result]
        mov rax, rax
    }
    return
}

pub fn vm_alloc_and_release() -> u64 @ rax abi(sysv64) frame(auto) {
    call vm_alloc_obj() -> fresh else .oom
    call vm_free_obj(fresh)
    comptime if is_x86_64 {
        mov rax, 1
    } else {
        mov x0, #1
    }
    return
.oom:
    zero rax
    return
}
