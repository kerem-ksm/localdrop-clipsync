/*
 * test_util.h — Bağımlılıksız minimal test yardımcıları.
 */
#ifndef LD_TEST_UTIL_H
#define LD_TEST_UTIL_H

#include <stdio.h>
#include <string.h>

static int g_test_failures = 0;
static int g_test_checks   = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        g_test_checks++;                                                     \
        if (!(cond)) {                                                       \
            g_test_failures++;                                               \
            fprintf(stderr, "  BAŞARISIZ %s:%d: %s\n", __FILE__, __LINE__,   \
                    #cond);                                                  \
        }                                                                    \
    } while (0)

#define CHECK_EQ_INT(a, b)                                                   \
    do {                                                                     \
        long long va_ = (long long)(a), vb_ = (long long)(b);                \
        g_test_checks++;                                                     \
        if (va_ != vb_) {                                                    \
            g_test_failures++;                                               \
            fprintf(stderr, "  BAŞARISIZ %s:%d: %s == %s (%lld != %lld)\n",  \
                    __FILE__, __LINE__, #a, #b, va_, vb_);                   \
        }                                                                    \
    } while (0)

#define CHECK_MEM(a, b, n) CHECK(memcmp((a), (b), (n)) == 0)

#define RUN(fn)                                                              \
    do {                                                                     \
        int before_ = g_test_failures;                                       \
        fn();                                                                \
        printf("[%s] %s\n", g_test_failures == before_ ? " OK " : "FAIL", #fn); \
    } while (0)

#define TEST_EXIT()                                                          \
    (printf("%d kontrol, %d hata\n", g_test_checks, g_test_failures),        \
     g_test_failures ? 1 : 0)

/* Test atlama kodu (CTest SKIP_RETURN_CODE). */
#define TEST_SKIP_CODE 77

#endif /* LD_TEST_UTIL_H */
