// End-to-end x86-64 test exercising structs, auto frames, locals, scoped regs,
// structured control flow, parallel-move typed calls, flag tracking, and pseudo-ops.

pub struct Pair layout(explicit) {
    a: u32 @ 0
    b: u32 @ 4
}

static_assert sizeof(Pair) == 8

extern fn c_sub(x: i64 @ rdi, y: i64 @ rsi) -> i64 @ rax abi(sysv64)

pub fn sum_1_to_n(n: u64 @ rdi) -> u64 @ rax abi(sysv64) frame(auto) {
    local acc: u64
    reg cur: u64 = rcx

    zero rax
    mov [acc], rax
    mov cur, n

    while cur != 0 {
        add [acc], cur
        dec cur
    }

    mov rax, [acc]
    return
}

pub fn sum_pair(p: ptr<Pair> @ rdi) -> u32 @ eax abi(sysv64) {
    mov eax, [p.a]
    add eax, [p.b]
    return
}

pub fn swap_sub(x: i64 @ rdi, y: i64 @ rsi) -> i64 @ rax abi(sysv64) frame(auto) {
    // Parallel-move cycle: passes (rsi, rdi) -> (rdi, rsi) using xchg!
    call c_sub(rsi, rdi)
    return
}

pub fn classify(v: i64 @ rdi) -> i64 @ rax abi(sysv64) {
    if v <s 0 {
        mov rax, -1
    } else if v == 0 {
        zero rax
    } else {
        mov rax, 1
    }
    return
}
