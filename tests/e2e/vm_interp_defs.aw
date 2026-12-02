// Shared definitions module imported by vm_interp_x86_64.aw

pub const VM_MAGIC: u64 = 0xA5A5

pub enum OpCode: u8 {
    OP_HALT = 0,
    OP_ADD  = 1,
    OP_SUB  = 2,
    OP_DOUBLE = 3,
}

pub bitstruct TaggedVal: u64 {
    payload: bits<60> @ 0
    tag:     bits<4>  @ 60
}

pub struct VmObj layout(explicit) {
    refcount: atomic<u32> @ 0
    mutex:    u32         @ 4
    guarded(mutex) {
        accum: i64        @ 8
    }
}

static_assert sizeof(VmObj) == 16
static_assert offsetof(VmObj, accum) == 8

pub macro ADD_ONE(dst: reg) clobbers(flags) {
    add dst, 1
}
