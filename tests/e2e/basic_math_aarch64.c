#include <assert.h>
#include <stdint.h>

struct Pair {
    uint32_t a;
    uint32_t b;
};

extern uint64_t sum_arm(uint64_t n);
extern uint32_t sum_pair_arm(const struct Pair* p);

int main(void) {
    assert(sum_arm(0) == 0);
    assert(sum_arm(1) == 1);
    assert(sum_arm(10) == 55);
    assert(sum_arm(100) == 5050);

    struct Pair p1 = {17, 25};
    assert(sum_pair_arm(&p1) == 42);

    struct Pair p2 = {0, 0};
    assert(sum_pair_arm(&p2) == 0);

    struct Pair p3 = {0x7fffffffu, 1u};
    assert(sum_pair_arm(&p3) == 0x80000000u);
    return 0;
}
