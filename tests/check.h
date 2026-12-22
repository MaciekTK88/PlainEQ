#pragma once
#include <cstdio>
#include <cstdlib>
inline int g_failed = 0, g_passed = 0;
#define CHECK(cond, ...)                                                     \
    do {                                                                     \
        if (cond) ++g_passed;                                                \
        else { ++g_failed; printf("  FAILED %s:%d  ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } \
    } while (0)
inline int report(const char* name) {
    printf("%s: %d passed, %d failed\n", name, g_passed, g_failed);
    return g_failed ? 1 : 0;
}
