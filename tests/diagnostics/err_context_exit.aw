// expected-error [E0405]
context Ctx {
    entry: jump
    pinned ip: ptr<u8> @ rbx
    exit: dispatch
}
handler bad_h in Ctx {
    nop
    ret
}
