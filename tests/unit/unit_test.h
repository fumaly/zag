/* tests/unit/unit_test.h - minimal assertion-based test framework. */
#ifndef ZAG_UNIT_TEST_H
#define ZAG_UNIT_TEST_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int ut_total = 0;
static int ut_failed = 0;

/* Build a path inside the platform temporary directory. */
static void ut_tmp_path(char *buf, size_t cap, const char *name) {
#ifdef _WIN32
    const char *dir = getenv("TEMP");
    if (!dir || !dir[0]) dir = getenv("TMP");
    if (!dir || !dir[0]) dir = ".";
#else
    const char *dir = getenv("TMPDIR");
    if (!dir || !dir[0]) dir = "/tmp";
#endif
    snprintf(buf, cap, "%s/%s", dir, name);
}

#define UT_CHECK(cond) do {                                              \
    ut_total++;                                                          \
    if (!(cond)) {                                                       \
        ut_failed++;                                                      \
        fprintf(stderr, "FAIL %s:%d: %s\\n", __FILE__, __LINE__, #cond);  \
    }                                                                    \
} while (0)

#define UT_CHECK_STR(a, b) do {                                          \
    ut_total++;                                                          \
    if (!a || strcmp((a), (b)) != 0) {                                   \
        ut_failed++;                                                      \
        fprintf(stderr, "FAIL %s:%d: \"%s\" != \"%s\"\n",                     \
                __FILE__, __LINE__, a ? a : "(null)", b);               \
    }                                                                    \
} while (0)

#define UT_SUMMARY() do {                                                \
    printf("%d checks, %d failed\\n", ut_total, ut_failed);              \
    return ut_failed ? 1 : 0;                                            \
} while (0)

#endif
