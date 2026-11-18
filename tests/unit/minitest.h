/* Tiny dependency-free test helpers. */
#ifndef BB_MINITEST_H
#define BB_MINITEST_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef BB_FIXTURE_DIR
#define BB_FIXTURE_DIR "tests/fixtures"
#endif

static int bb_t_run, bb_t_fail;

#define CHECK(cond)                                                                  \
    do {                                                                             \
        bb_t_run++;                                                                  \
        if (!(cond)) {                                                               \
            bb_t_fail++;                                                             \
            fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
        }                                                                            \
    } while (0)

#define CHECK_INT(a, b)                                                              \
    do {                                                                             \
        long long _a = (long long)(a), _b = (long long)(b);                          \
        bb_t_run++;                                                                  \
        if (_a != _b) {                                                              \
            bb_t_fail++;                                                             \
            fprintf(stderr, "  FAIL %s:%d: %s == %s (%lld vs %lld)\n", __FILE__,     \
                    __LINE__, #a, #b, _a, _b);                                       \
        }                                                                            \
    } while (0)

#define CHECK_STR(a, b)                                                              \
    do {                                                                             \
        const char *_a = (a), *_b = (b);                                             \
        bb_t_run++;                                                                  \
        if (!_a || !_b || strcmp(_a, _b) != 0) {                                     \
            bb_t_fail++;                                                             \
            fprintf(stderr, "  FAIL %s:%d: \"%s\" vs \"%s\"\n", __FILE__, __LINE__,  \
                    _a ? _a : "(null)", _b ? _b : "(null)");                         \
        }                                                                            \
    } while (0)

#define RUN(fn)                                                                      \
    do {                                                                             \
        fprintf(stderr, "[%s]\n", #fn);                                              \
        fn();                                                                        \
    } while (0)

#define TEST_RESULT()                                                                \
    (bb_t_fail ? (fprintf(stderr, "%d of %d checks FAILED\n", bb_t_fail, bb_t_run), 1) \
               : (printf("%s: %d checks passed\n", __FILE__, bb_t_run), 0))

/* Reads tests/fixtures/<name> into a malloc'd, NUL-terminated buffer. */
static inline char *read_fixture(const char *name, size_t *len_out)
{
    char path[256];
    snprintf(path, sizeof path, "%s/%s", BB_FIXTURE_DIR, name);
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "cannot open fixture %s\n", path); exit(2); }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = malloc((size_t)n + 1);
    if (!buf || fread(buf, 1, (size_t)n, f) != (size_t)n) exit(2);
    buf[n] = '\0';
    fclose(f);
    if (len_out) *len_out = (size_t)n;
    return buf;
}

#endif
