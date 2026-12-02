// End-to-end AArch64 test exercising structs, auto frames, locals, structured CF,
// flag tracking, and pseudo-ops across ELF64, Mach-O64, and PE/COFF64.

pub struct Pair layout(explicit) {
    a: u32 @ 0
    b: u32 @ 4
}

pub fn sum_arm(n: u64 @ x0) -> u64 @ x0 abi(aapcs64) frame(auto) {
    local acc: u64
    reg i: u64 = x1
    reg s: u64 = x2

    zero s
    mov i, n
    str s, [acc]

    while i != 0 {
        add s, s, i
        sub i, i, #1
    }

    mov x0, s
    return
}

pub fn sum_pair_arm(p: ptr<Pair> @ x0) -> u32 @ w0 abi(aapcs64) {
    ldr w1, [p.a]
    ldr w2, [p.b]
    add w0, w1, w2
    return
}
