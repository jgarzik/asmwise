#include <assert.h>
#include <stdint.h>
#include <stdlib.h>

struct VmObj {
    uint32_t refcount;
    uint32_t mutex;
    int64_t accum;
};

static int g_locks = 0;
static int g_allocs = 0;
static int g_frees = 0;

void vm_lock(void) { g_locks++; }
void vm_unlock(void) { g_locks--; }
struct VmObj* vm_alloc_obj(void) {
    g_allocs++;
    return (struct VmObj*)calloc(1, sizeof(struct VmObj));
}
void vm_free_obj(struct VmObj* o) {
    g_frees++;
    free(o);
}

extern const uint64_t vm_constants[2];
extern int64_t vm_exec_op(struct VmObj* obj, uint64_t op, int64_t operand);
extern uint64_t vm_alloc_and_release(void);

int main(void) {
    assert(vm_constants[0] == 0xA5A5);
    assert(vm_constants[1] == 60);

    struct VmObj obj = {0, 0, 10};
    assert(vm_exec_op(&obj, 1, 5) == 15);    // OP_ADD: 10 + 5 = 15
    assert(vm_exec_op(&obj, 3, 0) == 30);    // OP_DOUBLE: 15 * 2 = 30
    assert(vm_exec_op(&obj, 2, 7) == 23);    // OP_SUB: 30 - 7 = 23
    assert(vm_exec_op(&obj, 99, 0) == 24);   // else (macro ADD_ONE): 23 + 1 = 24
    assert(obj.refcount == 4);
    assert(g_locks == 0);

    assert(vm_alloc_and_release() == 1);
    assert(g_allocs == 1 && g_frees == 1);
    return 0;
}
