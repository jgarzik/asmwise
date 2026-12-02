#include "tests/test_harness.hpp"

int main(int argc, char** argv) {
    std::string_view filter;
    if (argc > 1) filter = argv[1];
    return aw::test::run_all(filter);
}
