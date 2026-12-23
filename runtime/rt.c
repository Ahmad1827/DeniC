// DeniC runtime: memory, text, lists, matrices, calculus, threads.
#include "rt.h"
#include <math.h>
#include <pthread.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

int dn_line;   // the line being executed, updated by risky operations
// Wishes, solvers and `imagine ... else` may try things that fail; dn_fail then jumps back to them.
typedef struct Trap { jmp_buf j; struct Trap *outer; } Trap;
static _Thread_local Trap *trap;
static _Thread_local char *trap_message;   // kept only while two halves of a divide are joined
#define TRAPPED(t) ((t).outer = trap, trap = &(t), setjmp((t).j))
_Noreturn void dn_fail(const char *fmt, ...) {
    va_list ap;
    if (trap) {
        Trap *t = trap;
        trap = t->outer;
        static _Thread_local char msg[1000];
        va_start(ap, fmt);
        vsnprintf(msg, sizeof msg, fmt, ap);
        trap_message = msg;
        longjmp(t->j, 1);
    }
    fflush(stdout);
    va_start(ap, fmt);
    if (dn_line) fprintf(stderr, "DeniC stopped at line %d: ", dn_line);
    else fprintf(stderr, "DeniC stopped: ");
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    _exit(1);
}
_Noreturn void dn_fail_msg(const char *m) { dn_fail("%s", m); }

// ---------- garbage collector: conservative mark and sweep ----------
typedef struct Obj { struct Obj *next; size_t size; int mark; int ptrs; } Obj;
static _Atomic(Obj *) heap;
static atomic_size_t live_bytes, live_count;
static size_t gc_limit = 64u << 20;
static atomic_int parallel;      // running divide threads; the collector waits for zero
static char *stack_base;
extern char __data_start[], _end[];
static Obj **table;
static size_t ntable;
static Obj **todo;
static size_t ntodo;

static int by_addr(const void *a, const void *b) {
    uintptr_t x = (uintptr_t)*(Obj *const *)a, y = (uintptr_t)*(Obj *const *)b;
    return (x > y) - (x < y);
}
__attribute__((no_sanitize("address"))) static void scan(const char *lo, const char *hi) {
    for (uintptr_t *p = (uintptr_t *)(((uintptr_t)lo + 7) & ~7ul); (char *)(p + 1) <= hi; p++) {
        uintptr_t v = *p;
        if (!ntable || v < (uintptr_t)table[0] || v > (uintptr_t)(table[ntable - 1] + 1) + table[ntable - 1]->size) continue;
        size_t l = 0, r = ntable;
        while (r - l > 1) { size_t m = (l + r) / 2; if ((uintptr_t)table[m] <= v) l = m; else r = m; }
        Obj *o = table[l];
        if (v >= (uintptr_t)(o + 1) && v <= (uintptr_t)(o + 1) + o->size && !o->mark) {
            o->mark = 1;
            if (o->ptrs) todo[ntodo++] = o;
        }
    }
}
// Scratch memory for bonds: taken and given back in order, so changing a variable makes no garbage.
enum { POOL = 1 << 20 };
static char *pool;
static size_t pool_used;
static void *scratch(size_t size) {
    size = (size + 15) & ~(size_t)15;
    if (parallel || pool_used + size > POOL) return dn_alloc(size, true);
    if (!pool && !(pool = malloc(POOL))) dn_fail("out of memory");
    void *p = pool + pool_used;
    pool_used += size;
    return memset(p, 0, size);
}
__attribute__((noinline)) static void collect(void) {
    jmp_buf regs;
    setjmp(regs);
    size_t n = atomic_load(&live_count);
    table = malloc(n * sizeof *table);
    todo = malloc(n * sizeof *todo);
    ntable = ntodo = 0;
    for (Obj *o = heap; o; o = o->next) table[ntable++] = o;
    qsort(table, ntable, sizeof *table, by_addr);
    scan((char *)&regs, stack_base);
    scan(__data_start, _end);
    if (pool) scan(pool, pool + pool_used);
    while (ntodo) { Obj *o = todo[--ntodo]; scan((char *)(o + 1), (char *)(o + 1) + o->size); }
    Obj *keep = NULL;
    size_t bytes = 0, count = 0;
    for (size_t i = 0; i < ntable; i++) {
        Obj *o = table[i];
        if (o->mark) { o->mark = 0; o->next = keep; keep = o; bytes += o->size + sizeof(Obj); count++; }
        else free(o);
    }
    heap = keep;
    live_bytes = bytes; live_count = count;
    gc_limit = bytes * 2 > (64u << 20) ? bytes * 2 : 64u << 20;
    free(table); free(todo);
}
__attribute__((noinline)) void *dn_alloc(size_t size, bool ptrs) {
    if (live_bytes > gc_limit && !parallel) collect();
    Obj *o = calloc(1, sizeof(Obj) + size + 1);
    if (!o) dn_fail("out of memory");
    o->size = size; o->ptrs = ptrs;
    live_bytes += size + sizeof(Obj);
    live_count++;
    Obj *h = heap;
    do o->next = h; while (!atomic_compare_exchange_weak(&heap, &h, o));
    return o + 1;
}

static uint64_t rng;
void dn_init(void *base) {
    stack_base = base;
    const char *seed = getenv("DENIC_SEED");
    rng = seed ? strtoull(seed, NULL, 10) * 2685821657736338717ull + 1 : (uint64_t)time(NULL) * 6364136223846793005ull ^ (uint64_t)getpid();
    if (!rng) rng = 1;
}
double dn_random(void) {
    rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
    return (double)(rng >> 11) / 9007199254740992.0;
}
Num dn_random_int(Num a, Num b) {
    int64_t lo = dn_num_int(a), hi = dn_num_int(b);
    if (hi < lo) dn_fail("random(%ld, %ld): the range is empty", lo, hi);
    return (Num){lo + (int64_t)(dn_random() * (double)(hi - lo + 1)), 1};
}

// ---------- threads for divide ----------
int dn_par_depth(void) {
    static int d = -1;
    if (d < 0) {
        const char *e = getenv("DENIC_THREADS");
        long n = e ? atol(e) : sysconf(_SC_NPROCESSORS_ONLN);
        int k = 0;
        while ((1L << k) < n) k++;
        d = n > 1 ? k + 1 : 0;
    }
    return d;
}
typedef struct { void (*f)(void *); void *arg; bool guarded; char *failed; } Job;
static void *run_job(void *p) {
    Job *j = p;
    Trap t;
    if (j->guarded && TRAPPED(t)) { j->failed = strdup(trap_message); return NULL; }
    j->f(j->arg);
    if (j->guarded) trap = t.outer;
    return NULL;
}
void dn_parallel(void (*f)(void *), void *a, void *b) {
    pthread_t t;
    Job j = {f, a, trap != NULL, NULL}, k = {f, b, trap != NULL, NULL};   // a failure must wait for the other half
    parallel++;
    bool alone = pthread_create(&t, NULL, run_job, &j);
    if (alone) run_job(&j);
    run_job(&k);
    if (!alone) pthread_join(t, NULL);
    parallel--;
    if (j.failed || k.failed) dn_fail("%s", j.failed ? j.failed : k.failed);
}

// ---------- lists ----------
static size_t stride(char k) { return k == 'n' || k == 'v' || k == 'c' || k == 'k' ? 16 : 8; }
struct Art;
void *dn_copy(const void *p, const char *desc);          // data.c
bool dn_eq(const void *a, const void *b, const char *desc);
static char *struct_text(const Slot *s, const char *desc), *complex_text(Vec2 a), *color_text(Num c), *art_text(const struct Art *a);   // art.c
bool dn_color_eq(Num a, Num b);
struct Map; static char *map_text(const struct Map *m, const char *desc);
static bool is_ref(char k) { return k == '[' || k == '{' || k == 's' || k == 'a'; }
static bool has_ptrs(char k) { return k != 'r' && k != 'b' && k != 'v' && k != 'c' && k != 'k'; }
List *dn_list(int64_t len, const char *desc) {   // desc describes the elements
    List *l = dn_alloc(sizeof(List), true);
    l->len = l->cap = len;
    l->data = dn_alloc((size_t)len * stride(*desc), has_ptrs(*desc));
    return l;
}
List *dn_list_copy(const List *l, const char *desc) {
    List *r = dn_list(l->len, desc);
    if (l->len) memcpy(r->data, l->data, (size_t)l->len * stride(*desc));
    if (is_ref(*desc)) for (int64_t i = 0; i < l->len; i++) ((void **)r->data)[i] = dn_copy(((void **)l->data)[i], desc);
    return r;
}
void *dn_list_at(const List *l, int64_t i, int64_t es) {
    if (__builtin_expect((uint64_t)i >= (uint64_t)l->len, 0)) dn_fail("index %ld is outside the list (it has %ld items, counted from 0)", i, l->len);
    return l->data + i * es;
}
void *dn_list_push(List *l, const char *desc) {
    size_t s = stride(*desc);
    if (l->len == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 4;
        char *d = dn_alloc((size_t)l->cap * s, has_ptrs(*desc));
        if (l->len) memcpy(d, l->data, (size_t)l->len * s);
        l->data = d;
    }
    return l->data + (size_t)l->len++ * s;
}
void *dn_list_pop(List *l, const char *desc) {
    if (!l->len) dn_fail("pop from an empty list");
    return l->data + (size_t)--l->len * stride(*desc);
}
List *dn_list_concat(const List *a, const List *b, const char *desc) {
    List *r = dn_list(a->len + b->len, desc), *x = dn_list_copy(a, desc), *y = dn_list_copy(b, desc);
    size_t s = stride(*desc);
    memcpy(r->data, x->data, (size_t)a->len * s);
    memcpy(r->data + (size_t)a->len * s, y->data, (size_t)b->len * s);
    return r;
}
static int slot_cmp(const void *a, const void *b, char k) {
    switch (k) {
        case 'n': return dn_num_cmp(*(Num *)a, *(Num *)b);
        case 'r': { double x = *(double *)a, y = *(double *)b; return (x > y) - (x < y); }
        case 't': return strcmp(*(char **)a, *(char **)b);
        case 'b': return *(bool *)a - *(bool *)b;
        case 'k': return !dn_color_eq(*(Num *)a, *(Num *)b);
        default: { const Vec2 *x = a, *y = b; return x->x != y->x || x->y != y->y; }
    }
}
bool dn_list_eq(const List *a, const List *b, const char *desc) {
    if (a->len != b->len) return false;
    size_t s = stride(*desc);
    for (int64_t i = 0; i < a->len; i++) {
        void *x = a->data + (size_t)i * s, *y = b->data + (size_t)i * s;
        if (is_ref(*desc) ? !dn_eq(*(void **)x, *(void **)y, desc) : slot_cmp(x, y, *desc) != 0) return false;
    }
    return true;
}
List *dn_merge(const List *a, const List *b, const char *desc) {
    List *r = dn_list(a->len + b->len, desc);
    size_t s = stride(*desc);
    int64_t i = 0, j = 0, k = 0;
    while (i < a->len || j < b->len) {
        char *x = a->data + (size_t)i * s, *y = b->data + (size_t)j * s;
        bool left = j == b->len || (i < a->len && slot_cmp(x, y, *desc) <= 0);
        memcpy(r->data + (size_t)k++ * s, left ? x : y, s);
        if (left) i++; else j++;
    }
    return r;
}
List *dn_sort(const List *a, const char *desc) {
    if (a->len < 2) return dn_list_copy(a, desc);
    int64_t m = a->len / 2;
    List l = {m, m, a->data}, r = {a->len - m, a->len - m, a->data + (size_t)m * stride(*desc)};
    return dn_merge(dn_sort(&l, desc), dn_sort(&r, desc), desc);
}
List *dn_range(int64_t a, int64_t b) {   // inclusive
    int64_t n = b >= a ? b - a + 1 : 0;
    List *l = dn_list(n, "n");
    for (int64_t i = 0; i < n; i++) ((Num *)l->data)[i] = (Num){a + i, 1};
    return l;
}
List *dn_list_real(const List *l) {
    List *r = dn_list(l->len, "r");
    for (int64_t i = 0; i < l->len; i++) ((double *)r->data)[i] = dn_num_real(((Num *)l->data)[i]);
    return r;
}
static void same_len(const List *a, const List *b) {
    if (a->len != b->len) dn_fail("these vectors have different lengths: %ld and %ld", a->len, b->len);
}
static double op_r(double a, double b, int op) { return op == '+' ? a + b : op == '-' ? a - b : op == '*' ? a * b : a / b; }
static Num op_n(Num a, Num b, int op) { return op == '+' ? dn_num_add(a, b) : op == '-' ? dn_num_sub(a, b) : op == '*' ? dn_num_mul(a, b) : dn_num_div(a, b); }
List *dn_vec_op(const List *a, const List *b, int op, bool real) {
    same_len(a, b);
    List *r = dn_list(a->len, real ? "r" : "n");
    for (int64_t i = 0; i < a->len; i++)
        if (real) ((double *)r->data)[i] = op_r(((double *)a->data)[i], ((double *)b->data)[i], op);
        else ((Num *)r->data)[i] = op_n(((Num *)a->data)[i], ((Num *)b->data)[i], op);
    return r;
}
List *dn_vec_scale_r(const List *a, double k, int op) {
    List *r = dn_list(a->len, "r");
    for (int64_t i = 0; i < a->len; i++) ((double *)r->data)[i] = op_r(((double *)a->data)[i], k, op);
    return r;
}
List *dn_vec_scale_n(const List *a, Num k, int op) {
    List *r = dn_list(a->len, "n");
    for (int64_t i = 0; i < a->len; i++) ((Num *)r->data)[i] = op_n(((Num *)a->data)[i], k, op);
    return r;
}
double dn_dot_r(const List *a, const List *b) {
    same_len(a, b);
    double s = 0;
    for (int64_t i = 0; i < a->len; i++) s += ((double *)a->data)[i] * ((double *)b->data)[i];
    return s;
}
Num dn_dot_n(const List *a, const List *b) {
    same_len(a, b);
    Num s = {0, 1};
    for (int64_t i = 0; i < a->len; i++) s = dn_num_add(s, dn_num_mul(((Num *)a->data)[i], ((Num *)b->data)[i]));
    return s;
}
double dn_sum_r(const List *a) { double s = 0; for (int64_t i = 0; i < a->len; i++) s += ((double *)a->data)[i]; return s; }
Num dn_sum_n(const List *a) { Num s = {0, 1}; for (int64_t i = 0; i < a->len; i++) s = dn_num_add(s, ((Num *)a->data)[i]); return s; }

// ---------- matrices ----------
static Mat *mat_new(int64_t r, int64_t c) {
    Mat *m = dn_alloc(sizeof(Mat) + 8 * (size_t)(r * c), false);
    m->r = r; m->c = c;
    return m;
}
Mat *dn_mat(const List *rows) {
    int64_t c = rows->len ? ((List **)rows->data)[0]->len : 0;
    Mat *m = mat_new(rows->len, c);
    for (int64_t i = 0; i < rows->len; i++) {
        List *l = ((List **)rows->data)[i];
        if (l->len != c) dn_fail("matrix rows have different lengths: %ld and %ld", c, l->len);
        memcpy(m->a + i * c, l->data, 8 * (size_t)c);
    }
    return m;
}
double dn_mat_at(const Mat *m, int64_t i, int64_t j) {
    if (i < 0 || j < 0 || i >= m->r || j >= m->c) dn_fail("[%ld, %ld] is outside this %ldx%ld matrix", i, j, m->r, m->c);
    return m->a[i * m->c + j];
}
Mat *dn_mat_op(const Mat *a, const Mat *b, int op) {
    if (a->r != b->r || a->c != b->c) dn_fail("matrix sizes don't match: %ldx%ld and %ldx%ld", a->r, a->c, b->r, b->c);
    Mat *m = mat_new(a->r, a->c);
    for (int64_t i = 0; i < a->r * a->c; i++) m->a[i] = op_r(a->a[i], b->a[i], op);
    return m;
}
Mat *dn_mat_scale(const Mat *a, double k, int op) {
    Mat *m = mat_new(a->r, a->c);
    for (int64_t i = 0; i < a->r * a->c; i++) m->a[i] = op_r(a->a[i], k, op);
    return m;
}
Mat *dn_mat_mul(const Mat *a, const Mat *b) {
    if (a->c != b->r) dn_fail("can't multiply a %ldx%ld matrix by a %ldx%ld one", a->r, a->c, b->r, b->c);
    Mat *m = mat_new(a->r, b->c);
    for (int64_t i = 0; i < a->r; i++)
        for (int64_t k = 0; k < a->c; k++)
            for (int64_t j = 0; j < b->c; j++) m->a[i * b->c + j] += a->a[i * a->c + k] * b->a[k * b->c + j];
    return m;
}
List *dn_mat_vec(const Mat *a, const List *v) {
    if (a->c != v->len) dn_fail("can't multiply a %ldx%ld matrix by a vector of length %ld", a->r, a->c, v->len);
    List *r = dn_list(a->r, "r");
    for (int64_t i = 0; i < a->r; i++)
        for (int64_t j = 0; j < a->c; j++) ((double *)r->data)[i] += a->a[i * a->c + j] * ((double *)v->data)[j];
    return r;
}
Mat *dn_transpose(const Mat *a) {
    Mat *m = mat_new(a->c, a->r);
    for (int64_t i = 0; i < a->r; i++) for (int64_t j = 0; j < a->c; j++) m->a[j * a->r + i] = a->a[i * a->c + j];
    return m;
}
Mat *dn_identity(Num n) {
    int64_t k = dn_num_int(n);
    if (k < 0) dn_fail("identity(%ld): the size can't be negative", k);
    Mat *m = mat_new(k, k);
    for (int64_t i = 0; i < k; i++) m->a[i * k + i] = 1;
    return m;
}
// Gaussian elimination on copies of a and b; returns det(a), leaves the solution in b.
static double eliminate(const Mat *a0, Mat *b) {
    if (a0->r != a0->c) dn_fail("this needs a square matrix, not %ldx%ld", a0->r, a0->c);
    int64_t n = a0->r, w = b ? b->c : 0;
    Mat *a = mat_new(n, n);
    memcpy(a->a, a0->a, 8 * (size_t)(n * n));
    double det = 1, big = 0;
    for (int64_t i = 0; i < n * n; i++) big = fmax(big, fabs(a->a[i]));
    for (int64_t k = 0; k < n; k++) {
        int64_t p = k;
        for (int64_t i = k + 1; i < n; i++) if (fabs(a->a[i * n + k]) > fabs(a->a[p * n + k])) p = i;
        if (fabs(a->a[p * n + k]) <= big * 1e-14) return 0;
        if (p != k) {
            det = -det;
            for (int64_t j = 0; j < n; j++) { double t = a->a[k * n + j]; a->a[k * n + j] = a->a[p * n + j]; a->a[p * n + j] = t; }
            for (int64_t j = 0; j < w; j++) { double t = b->a[k * w + j]; b->a[k * w + j] = b->a[p * w + j]; b->a[p * w + j] = t; }
        }
        double d = a->a[k * n + k];
        det *= d;
        for (int64_t i = 0; i < n; i++) {
            if (i == k || (!b && i < k)) continue;
            double f = a->a[i * n + k] / d;
            for (int64_t j = k; j < n; j++) a->a[i * n + j] -= f * a->a[k * n + j];
            for (int64_t j = 0; j < w; j++) b->a[i * w + j] -= f * b->a[k * w + j];
        }
    }
    for (int64_t i = 0; i < n; i++) for (int64_t j = 0; j < w; j++) b->a[i * w + j] /= a->a[i * n + i];
    return det;
}
double dn_det(const Mat *a) { return eliminate(a, NULL); }
Mat *dn_inverse(const Mat *a) {
    Mat *b = dn_identity((Num){a->r, 1});
    if (eliminate(a, b) == 0) dn_fail("this matrix has no inverse");
    return b;
}
List *dn_solve(const Mat *a, const List *v) {
    if (a->r != v->len) dn_fail("solve: %ld equations but %ld right-hand values", a->r, v->len);
    Mat *b = mat_new(v->len, 1);
    memcpy(b->a, v->data, 8 * (size_t)v->len);
    if (eliminate(a, b) == 0) dn_fail("solve: this system has no single solution");
    List *r = dn_list(v->len, "r");
    memcpy(r->data, b->a, 8 * (size_t)v->len);
    return r;
}

// ---------- text ----------
char *dn_real_text(double x) {
    char b[40];
    int n = snprintf(b, sizeof b, "%.12g", x == 0 ? 0.0 : x);
    return memcpy(dn_alloc((size_t)n + 1, false), b, (size_t)n + 1);
}
char *dn_concat(const char *a, const char *b) {
    size_t x = strlen(a), y = strlen(b);
    char *s = dn_alloc(x + y + 1, false);
    memcpy(s, a, x); memcpy(s + x, b, y);
    return s;
}
static char *joined(const char *open, const char *close, char **parts, int64_t n) {
    size_t len = strlen(open) + strlen(close) + 1;
    for (int64_t i = 0; i < n; i++) len += strlen(parts[i]) + 2;
    char *s = dn_alloc(len, false), *p = stpcpy(s, open);
    for (int64_t i = 0; i < n; i++) { if (i) p = stpcpy(p, ", "); p = stpcpy(p, parts[i]); }
    strcpy(p, close);
    return s;
}
char *dn_text_of(const void *slot, const char *d) {
    switch (*d) {
        case 'n': return dn_num_text(*(const Num *)slot);
        case 'r': return dn_real_text(*(const double *)slot);
        case 'b': return *(const bool *)slot ? "true" : "false";
        case 't': return *(char *const *)slot;
        case 'c': return complex_text(*(const Vec2 *)slot);
        case 'k': return color_text(*(const Num *)slot);
        case 's': return struct_text(*(Slot *const *)slot, d);
        case 'a': return art_text(*(struct Art *const *)slot);
        case '{': return map_text(*(struct Map *const *)slot, d);
        case 'v': {
            char *p[2] = {dn_real_text(((const Vec2 *)slot)->x), dn_real_text(((const Vec2 *)slot)->y)};
            return joined("(", ")", p, 2);
        }
        case '[': {
            const List *l = *(List *const *)slot;
            char **p = dn_alloc(8 * (size_t)l->len, true);
            for (int64_t i = 0; i < l->len; i++) p[i] = dn_text_of(l->data + (size_t)i * stride(d[1]), d + 1);
            return joined("[", "]", p, l->len);
        }
        default: {
            const Mat *m = *(Mat *const *)slot;
            size_t w = 1, len = 1;
            char **p = dn_alloc(8 * (size_t)(m->r * m->c), true);
            for (int64_t i = 0; i < m->r * m->c; i++) { p[i] = dn_real_text(m->a[i]); if (strlen(p[i]) > w) w = strlen(p[i]); }
            len += (size_t)m->r * ((size_t)m->c * (w + 2) + 4);
            char *s = dn_alloc(len, false), *q = s;
            for (int64_t i = 0; i < m->r; i++) {
                q = stpcpy(q, i ? "\n[" : "[");
                for (int64_t j = 0; j < m->c; j++) q += sprintf(q, "%s%*s", j ? "  " : "", (int)w, p[i * m->c + j]);
                q = stpcpy(q, "]");
            }
            return s;
        }
    }
}
void dn_print(const char *s, bool last) { fputs(s, stdout); putchar(last ? '\n' : ' '); }
char *dn_input(const char *prompt) {
    fputs(prompt, stdout); fflush(stdout);
    char *line = NULL; size_t cap = 0;
    ssize_t n = getline(&line, &cap, stdin);
    if (n < 0) n = 0;
    while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) n--;
    char *s = dn_alloc((size_t)n + 1, false);
    if (n) memcpy(s, line, (size_t)n);
    free(line);
    return s;
}
int64_t dn_text_len(const char *s) { int64_t n = 0; for (; *s; s++) n += (*s & 0xC0) != 0x80; return n; }
bool dn_text_eq(const char *a, const char *b) { return !strcmp(a, b); }
int dn_text_cmp(const char *a, const char *b) { return strcmp(a, b); }

// ---------- calculus ----------
double dn_fmod(double a, double b) { double r = fmod(a, b); return r != 0 && (r < 0) != (b < 0) ? r + b : r; }
double dn_root(double v, double k, double old) {
    if (k == 2) { double r = sqrt(v); return old < 0 ? -r : r; }
    if (k == floor(k) && fmod(k, 2) != 0) return v < 0 ? -pow(-v, 1 / k) : pow(v, 1 / k);
    double r = pow(v, 1 / k);
    return old < 0 && k == floor(k) ? -r : r;
}
bool dn_close(double a, double b) {
    double s = fmax(1, fmax(fabs(a), fabs(b)));
    return isfinite(a) && isfinite(b) && fabs(a - b) <= 1e-9 * s;
}
// Newton's method from several starting points. NaN if nothing converges.
double dn_newton(double (*g)(void *, double), void *env, double x0) {
    static const double starts[] = {0, 1, -1, 0.1, 10, -10, 100, -100, 1000};
    for (int s = 0; s < 9; s++) {
        double x = s ? starts[s] : (isfinite(x0) ? x0 : 1);
        for (int i = 0; i < 100; i++) {
            double y = g(env, x), h = 1e-6 * fmax(1, fabs(x));
            if (!isfinite(y)) break;
            if (y == 0) return x;
            double d = (g(env, x + h) - g(env, x - h)) / (2 * h), step = y / d;
            if (!isfinite(step)) break;
            x -= step;
            if (fabs(step) <= 1e-14 * fmax(1, fabs(x))) {
                if (fabs(g(env, x)) <= 1e-9 * fmax(1, fabs(x))) return x;
                break;
            }
        }
        if (isfinite(x) && fabs(g(env, x)) <= 1e-12) return x;
    }
    return NAN;
}
static double plain(void *f, double x) { return ((double (*)(double))f)(x); }
double dn_find_root(double (*f)(double), double x0) {
    double r = dn_newton(plain, (void *)f, x0);
    if (isnan(r)) dn_fail("root: no solution found near %g", x0);
    return r;
}
static double simpson(double (*f)(double), double a, double b, double fa, double fm, double fb, double whole, double eps, int depth) {
    double m = (a + b) / 2, l = f((a + m) / 2), r = f((m + b) / 2);
    double left = (m - a) / 6 * (fa + 4 * l + fm), right = (b - m) / 6 * (fm + 4 * r + fb), d = left + right - whole;
    if (depth <= 0 || fabs(d) <= 15 * eps) return left + right + d / 15;
    return simpson(f, a, m, fa, l, fm, left, eps / 2, depth - 1) + simpson(f, m, b, fm, r, fb, right, eps / 2, depth - 1);
}
double dn_integral(double (*f)(double), double a, double b) {
    double s = 0;
    for (int i = 0; i < 16; i++) {   // fixed pieces first, so narrow features aren't skipped
        double x = a + (b - a) * i / 16, y = a + (b - a) * (i + 1) / 16;
        double fx = f(x), fm = f((x + y) / 2), fy = f(y);
        s += simpson(f, x, y, fx, fm, fy, (y - x) / 6 * (fx + 4 * fm + fy), 1e-13, 30);
    }
    if (!isfinite(s)) dn_fail("integral: the function isn't finite everywhere on this interval");
    return s;
}
