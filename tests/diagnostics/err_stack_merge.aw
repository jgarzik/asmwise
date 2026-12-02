// expected-error [E0401]
fn bad_stack_merge(x: u64 @ rdi) abi(sysv64) {
    push rbx
    test x, x
    jz .done
    pop rbx
.done:
    ret
}
