// expected-error [E0403]
// Callee-saved registers restored in the wrong order: rbx ends up holding r12's
// entry value and r12 holds rbx's. Both were "pushed and popped", but the values
// are swapped, so the caller's registers are corrupted.
pub fn swapped_restore() abi(sysv64) {
    push rbx
    push r12
    pop rbx
    pop r12
    ret
}
