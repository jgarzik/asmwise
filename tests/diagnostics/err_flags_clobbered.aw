// expected-error [E0502]
fn bad_flags(a: u64 @ rdi, b: u64 @ rsi) -> u64 @ rax abi(sysv64) {
    cmp a, b -> f
    add a, 1
    je f, .eq
    zero rax
    ret
.eq:
    mov rax, 1
    ret
}
