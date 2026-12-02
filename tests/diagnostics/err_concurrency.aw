// expected-error [E0603]
// expected-error [E0604]
// expected-error [E0605]
struct Shared layout(explicit) {
    mu: u32 @ 0
    cnt: atomic<u32> @ 4
    guarded(mu) {
        val: u64 @ 8
    }
}
extern fn acq() abi(sysv64) acquires(mu)
fn bad_locks(s: ptr<Shared> @ rdi) abi(sysv64) frame(auto) {
    mov eax, [s.cnt]
    mov rcx, [s.val]
    call acq()
    return
}
