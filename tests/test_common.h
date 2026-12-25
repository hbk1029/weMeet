#pragma once

#include <cstdio>

namespace WeMeetTest {
inline int& passedCases()    { static int n = 0; return n; }
inline int& failedCases()    { static int n = 0; return n; }
inline bool& currentFailed() { static bool f = false; return f; }
} // namespace WeMeetTest

// 仅在 void testXxx() 顶层用例函数中使用；按值求值，兼容 C++14 static constexpr 常量
#define TEST_CHECK(cond)                                                          \
    do {                                                                          \
        if (!(cond)) {                                                            \
            std::fprintf(stderr, "[FAIL] %s (%s:%d)\n", #cond, __FILE__, __LINE__); \
            WeMeetTest::currentFailed() = true;                                   \
            return;                                                               \
        }                                                                         \
    } while (0)

#define TEST_RUN(fn)                                                              \
    do {                                                                          \
        WeMeetTest::currentFailed() = false;                                      \
        fn();                                                                     \
        if (WeMeetTest::currentFailed()) {                                        \
            ++WeMeetTest::failedCases();                                          \
        } else {                                                                  \
            ++WeMeetTest::passedCases();                                          \
            std::printf("[PASS] %s\n", #fn);                                      \
        }                                                                         \
    } while (0)

#define TEST_SUMMARY(suite)                                                       \
    do {                                                                          \
        std::printf("\n[%s] %d passed, %d failed\n",                              \
                    suite, WeMeetTest::passedCases(), WeMeetTest::failedCases()); \
        return WeMeetTest::failedCases() == 0 ? 0 : 1;                            \
    } while (0)
