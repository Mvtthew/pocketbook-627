/* testutil.h: tiny test helpers, no framework. */
#ifndef PBM_TESTUTIL_H
#define PBM_TESTUTIL_H

#include <stdio.h>
#include <string.h>

static int tu_fails, tu_checks;

#define CHECK(cond)                                                              \
    do {                                                                         \
        tu_checks++;                                                             \
        if (!(cond)) {                                                           \
            tu_fails++;                                                          \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                        \
    } while (0)

#define CHECK_STR(a, b)                                                          \
    do {                                                                         \
        const char *tu_a = (a), *tu_b = (b);                                     \
        tu_checks++;                                                             \
        if (!tu_a || !tu_b || strcmp(tu_a, tu_b) != 0) {                         \
            tu_fails++;                                                          \
            fprintf(stderr, "%s:%d: CHECK_STR failed: %s == \"%s\", want \"%s\"\n", \
                    __FILE__, __LINE__, #a, tu_a ? tu_a : "(null)",              \
                    tu_b ? tu_b : "(null)");                                     \
        }                                                                        \
    } while (0)

#define CHECK_INT(a, b)                                                          \
    do {                                                                         \
        long long tu_a = (long long)(a), tu_b = (long long)(b);                  \
        tu_checks++;                                                             \
        if (tu_a != tu_b) {                                                      \
            tu_fails++;                                                          \
            fprintf(stderr, "%s:%d: CHECK_INT failed: %s == %lld, want %lld\n",   \
                    __FILE__, __LINE__, #a, tu_a, tu_b);                         \
        }                                                                        \
    } while (0)

/* Return value for main(). */
#define TEST_DONE(name)                                                          \
    (printf("%s: %d checks, %d failed\n", (name), tu_checks, tu_fails),          \
     tu_fails ? 1 : 0)

#endif
