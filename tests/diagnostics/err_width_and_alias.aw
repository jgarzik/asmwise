// expected-error [E0204]
// expected-error [E0301]
struct S { f: u32 }
fn bad_types(p: ptr<S> @ rdi) abi(sysv64) {
    reg a = rbx
    reg b = ebx
    mov rax, [p.f]
    ret
}
