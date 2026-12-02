#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <functional>
#include <source_location>
#include <string>
#include <string_view>
#include <vector>

namespace aw::test {

struct TestCase {
    std::string_view suite;
    std::string_view name;
    void (*fn)();
};

struct TestState {
    uint32_t current_failures = 0;
    uint32_t total_passed = 0;
    uint32_t total_failed = 0;
    std::vector<TestCase> cases;

    static TestState& instance() {
        static TestState s;
        return s;
    }
};

struct Registrar {
    Registrar(std::string_view suite, std::string_view name, void (*fn)()) {
        TestState::instance().cases.push_back(TestCase{suite, name, fn});
    }
};

inline void record_failure(std::string_view expr, std::string_view detail,
                           std::source_location loc = std::source_location::current()) {
    ++TestState::instance().current_failures;
    std::fprintf(stderr, "  FAIL %s:%u: %.*s%s%.*s\n",
                 loc.file_name(), loc.line(),
                 static_cast<int>(expr.size()), expr.data(),
                 detail.empty() ? "" : " -- ",
                 static_cast<int>(detail.size()), detail.data());
}

template <typename A, typename B>
inline void check_eq(const A& a, const B& b, std::string_view ea, std::string_view eb,
                     std::source_location loc = std::source_location::current()) {
    if (!(a == b)) {
        std::string msg = std::format("{} == {}", ea, eb);
        record_failure(msg, "values differ", loc);
    }
}

inline int run_all(std::string_view filter = {}) {
    auto& st = TestState::instance();
    for (const auto& tc : st.cases) {
        std::string full = std::format("{}.{}", tc.suite, tc.name);
        if (!filter.empty() && full.find(filter) == std::string::npos) continue;
        st.current_failures = 0;
        tc.fn();
        if (st.current_failures == 0) {
            ++st.total_passed;
        } else {
            ++st.total_failed;
            std::fprintf(stderr, "[FAIL] %s (%u assertion(s) failed)\n",
                         full.c_str(), st.current_failures);
        }
    }
    std::printf("[TEST] %u passed, %u failed (%zu registered)\n",
                st.total_passed, st.total_failed, st.cases.size());
    return st.total_failed == 0 ? 0 : 1;
}

}  // namespace aw::test

#define AW_TEST(suite, name)                                                   \
    static void aw_test_##suite##_##name();                                    \
    static ::aw::test::Registrar aw_reg_##suite##_##name(                      \
        #suite, #name, &aw_test_##suite##_##name);                             \
    static void aw_test_##suite##_##name()

#define AW_CHECK(cond)                                                         \
    do {                                                                       \
        if (!(cond)) {                                                         \
            ::aw::test::record_failure(#cond, "");                             \
        }                                                                      \
    } while (0)

#define AW_CHECK_EQ(a, b)                                                      \
    ::aw::test::check_eq((a), (b), #a, #b)

#define AW_REQUIRE(cond)                                                       \
    do {                                                                       \
        if (!(cond)) {                                                         \
            ::aw::test::record_failure(#cond, "(fatal)");                      \
            return;                                                            \
        }                                                                      \
    } while (0)
