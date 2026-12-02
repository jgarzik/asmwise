// expected-error [E0504]
extern fn alloc_buf(n: usize) -> ptr<u64> @ rax abi(sysv64) fails(rax == 0) must_check
fn bad_must_check() abi(sysv64) frame(auto) {
    call alloc_buf(32)
    mov qword [rax], 9
    return
}
