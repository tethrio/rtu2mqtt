#ifndef TEST_UTIL_H
#define TEST_UTIL_H
#include <stdio.h>
#include <stdlib.h>

static int g_failures;
#define CHECK(cond) do { if (!(cond)) { g_failures++; \
    fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define REQUIRE(cond) do { if (!(cond)) { \
    fprintf(stderr, "%s:%d: REQUIRE failed: %s\n", __FILE__, __LINE__, #cond); exit(1); } } while (0)
#define TEST_DONE() do { if (g_failures) { fprintf(stderr, "%d check(s) failed\n", g_failures); \
    return 1; } printf("all checks passed\n"); return 0; } while (0)
#endif
