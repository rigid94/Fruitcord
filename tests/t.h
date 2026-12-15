// t.h - the tests' few macros: CHECK*, then T_END() as main's return.
#pragma once
#include <stdio.h>
#include <string.h>

static int t_fail, t_n;
#define CHECK(c) do { t_n++; if (!(c)) { t_fail++; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_STR(a, b) do { const char *a_ = (a), *b_ = (b); t_n++; \
    if (strcmp(a_, b_)) { t_fail++; printf("FAIL %s:%d  %s\n       got  \"%s\"\n       want \"%s\"\n", __FILE__, __LINE__, #a, a_, b_); } } while (0)
#define CHECK_INT(a, b) do { long long a_ = (long long)(a), b_ = (long long)(b); t_n++; \
    if (a_ != b_) { t_fail++; printf("FAIL %s:%d  %s: got %lld, want %lld\n", __FILE__, __LINE__, #a, a_, b_); } } while (0)
#define T_END() do { printf("%d checks, %d failed\n", t_n, t_fail); return t_fail != 0; } while (0)
