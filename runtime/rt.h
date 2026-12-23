// DeniC runtime: shared types. The compiler (src/codegen.c) relies on these layouts.
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

// Exact fraction n/d in lowest terms, d > 0. If d == 0, n is a pointer to a Big.
typedef struct { int64_t n, d; } Num;
typedef struct { double x, y; } Vec2;
typedef struct { int64_t len, cap; char *data; } List;
typedef struct { int64_t r, c; double a[]; } Mat;
// Every DeniC value fits in one slot.
typedef union { Num n; double r; bool b; char *t; Vec2 v; List *l; Mat *m; struct Art *a; } Slot;

_Noreturn void dn_fail(const char *fmt, ...);
void *dn_alloc(size_t size, bool has_pointers);

Num dn_num_add(Num a, Num b);
Num dn_num_sub(Num a, Num b);
Num dn_num_mul(Num a, Num b);
Num dn_num_div(Num a, Num b);
double dn_num_real(Num a);
int dn_num_cmp(Num a, Num b);
int64_t dn_num_int(Num a);
char *dn_num_text(Num a);
Num dn_num_parse(const char *s);
char *dn_real_text(double x);
char *dn_text_of(const void *slot, const char *desc);
bool dn_close(double a, double b);
Num dn_num_of_real(double x);
char *dn_concat(const char *a, const char *b);
