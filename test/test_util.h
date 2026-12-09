/*
 * test_util.h -- a deliberately tiny assert framework for the host tests.
 *
 * Why not Unity (which ships with ESP-IDF): these tests build on a laptop
 * with nothing but cc and make, so that any of the three of us can run them
 * without an ESP-IDF environment activated. Pulling in a framework for what
 * amounts to "count failures and print them" would cost more than it saves,
 * and we would still have to explain it in the interview.
 *
 * It does NOT abort on the first failure. A failing timing test usually fails
 * in a pattern -- every tick, or only after a reset -- and seeing twenty
 * lines of that tells you far more than seeing the first one. Output is
 * capped so a systematically broken function cannot bury the summary.
 *
 * Header-only and static, so each test binary gets its own counters and the
 * Makefile has no extra object to build.
 */
#ifndef TEST_UTIL_H
#define TEST_UTIL_H

#include <stdio.h>
#include <string.h>

#define TU_MAX_PRINTED 15

static int         tu_checks;
static int         tu_fails;
static int         tu_printed;
static const char *tu_group = "";

/* Label the section of a test file the following checks belong to, so a
 * failure says which scenario broke, not just which line. */
static inline void tu_group_set(const char *name)
{
    tu_group = name;
    printf("  -- %s\n", name);
}

static inline void tu_fail_header(const char *file, int line)
{
    tu_fails++;
    if (tu_printed < TU_MAX_PRINTED) {
        tu_printed++;
        printf("    FAIL [%s] %s:%d\n      ", tu_group, file, line);
    }
}

static inline int tu_should_print(void)
{
    return tu_printed <= TU_MAX_PRINTED;
}

static inline void tu_check(int ok, const char *expr, const char *file, int line)
{
    tu_checks++;
    if (ok) {
        return;
    }
    tu_fail_header(file, line);
    if (tu_should_print()) {
        printf("%s\n", expr);
    }
}

static inline void tu_eq_i(long long got, long long want, const char *expr,
                    const char *file, int line)
{
    tu_checks++;
    if (got == want) {
        return;
    }
    tu_fail_header(file, line);
    if (tu_should_print()) {
        printf("%s == %lld, expected %lld\n", expr, got, want);
    }
}

/* Within a tolerance, for the smoothed estimates: an EWMA is not supposed to
 * land on an exact value and a test that demanded one would be testing the
 * arithmetic rather than the behaviour. */
static inline void tu_near_i(long long got, long long want, long long tol,
                      const char *expr, const char *file, int line)
{
    tu_checks++;
    const long long d = (got > want) ? (got - want) : (want - got);
    if (d <= tol) {
        return;
    }
    tu_fail_header(file, line);
    if (tu_should_print()) {
        printf("%s == %lld, expected %lld +/- %lld\n", expr, got, want, tol);
    }
}

#define TU_GROUP(name)        tu_group_set(name)
#define TU_CHECK(cond)        tu_check((cond) ? 1 : 0, #cond, __FILE__, __LINE__)
#define TU_EQ(got, want)      tu_eq_i((long long)(got), (long long)(want), #got, __FILE__, __LINE__)
#define TU_NEAR(got, want, t) tu_near_i((long long)(got), (long long)(want), (long long)(t), #got, __FILE__, __LINE__)

static inline int tu_report(const char *suite)
{
    if (tu_fails > tu_printed) {
        printf("    ... and %d more failures\n", tu_fails - tu_printed);
    }
    printf("%s: %d checks, %d failures -- %s\n",
           suite, tu_checks, tu_fails, tu_fails ? "FAILED" : "ok");
    return tu_fails ? 1 : 0;
}

#endif /* TEST_UTIL_H */
