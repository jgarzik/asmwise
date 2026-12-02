// expected-error [E0303]
fn bad_spill(x: u64 @ rdi) -> u64 @ rax abi(sysv64) {
    reg a: u64 = auto(callee_saved, exclude: rbx, r12, r13, r14, r15)
    mov a, x
    mov rax, a
    return
}
