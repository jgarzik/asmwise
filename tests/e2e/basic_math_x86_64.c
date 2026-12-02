#include <assert.h>
#include <stdint.h>
#include <stdio.h>

struct Pair {
    uint32_t a;
    uint32_t b;
};

int64_t c_sub(int64_t x, int64_t y) { return x - y; }

extern uint64_t sum_1_to_n(uint64_t n);
extern uint32_t sum_pair(const struct Pair* p);
extern int64_t swap_sub(int64_t x, int64_t y);
extern int64_t classify(int64_t v);

int main(void) {
    assert(sum_1_to_n(0) == 0);
    assert(sum_1_to_n(10) == 55);
    assert(sum_1_to_n(100) == 5050);

    struct Pair p = {17, 25};
    assert(sum_pair(&p) == 42);

    // swap_sub(10, 30) calls c_sub(30, 10) == 20
    assert(swap_sub(10, 30) == 20);

    assert(classify(-5) == -1);
    assert(classify(0) == 0);
    assert(classify(9) == 1);
    return 0;
}
