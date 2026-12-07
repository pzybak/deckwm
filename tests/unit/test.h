/* Minimal header-only unit test framework.
 *
 *   TEST(name) { CHECK(expr); CHECK_EQ_INT(a, b); CHECK_EQ_STR(a, b); }
 *   int main(void) { RUN(name); return test_summary(); }
 */
#ifndef DECKWM_TEST_H
#define DECKWM_TEST_H

#include <stdio.h>
#include <string.h>

static int test_failures;
static int test_count;
static int test_current_failed;

#define TEST(name) static void name(void)

#define RUN(name)                                                     \
    do {                                                              \
        test_current_failed = 0;                                      \
        test_count++;                                                 \
        name();                                                       \
        printf("%s %s\n", test_current_failed ? "FAIL" : "ok  ", #name); \
        if (test_current_failed)                                      \
            test_failures++;                                          \
    } while (0)

#define CHECK(expr)                                                   \
    do {                                                              \
        if (!(expr)) {                                                \
            fprintf(stderr, "  %s:%d: CHECK(%s) failed\n",            \
                    __FILE__, __LINE__, #expr);                       \
            test_current_failed = 1;                                  \
        }                                                             \
    } while (0)

#define CHECK_EQ_INT(a, b)                                            \
    do {                                                              \
        long long va_ = (long long)(a), vb_ = (long long)(b);         \
        if (va_ != vb_) {                                             \
            fprintf(stderr, "  %s:%d: %s == %s failed (%lld vs %lld)\n", \
                    __FILE__, __LINE__, #a, #b, va_, vb_);            \
            test_current_failed = 1;                                  \
        }                                                             \
    } while (0)

#define CHECK_EQ_STR(a, b)                                            \
    do {                                                              \
        const char *sa_ = (a), *sb_ = (b);                            \
        if (!sa_ || !sb_ || strcmp(sa_, sb_) != 0) {                  \
            fprintf(stderr, "  %s:%d: %s == %s failed (\"%s\" vs \"%s\")\n", \
                    __FILE__, __LINE__, #a, #b,                       \
                    sa_ ? sa_ : "(null)", sb_ ? sb_ : "(null)");      \
            test_current_failed = 1;                                  \
        }                                                             \
    } while (0)

static inline int test_summary(void)
{
    printf("%d/%d passed\n", test_count - test_failures, test_count);
    return test_failures ? 1 : 0;
}

#endif
