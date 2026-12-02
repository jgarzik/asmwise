// expected-error [E0501]
extern fn ext_fn() abi(sysv64)
fn bad_clobber(x: u64 @ rdi) -> u64 @ rax abi(sysv64) frame(auto) {
    reg len: u64 = rcx
    mov len, x
    call ext_fn
    add len, 1
    mov rax, len
    return
}
