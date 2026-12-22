// Exact numbers: 64-bit fractions with an automatic big-number fallback.
#include "rt.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef __int128 i128;
typedef unsigned __int128 u128;
typedef struct { int neg, len; uint32_t w[]; } BI;   // little-endian magnitude
typedef struct { BI *n, *d; } Big;

#define SMALL(a) __builtin_expect((a).d != 0, 1)
#define INTS(a, b) __builtin_expect((a).d == 1 && (b).d == 1, 1)

// ---------- big integers ----------
static BI *bi_new(int len) {
    BI *b = dn_alloc(sizeof(BI) + 4 * (size_t)(len ? len : 1), false);
    b->len = len;
    return b;
}
static BI *bi_trim(BI *b) {
    while (b->len && !b->w[b->len - 1]) b->len--;
    if (!b->len) b->neg = 0;
    return b;
}
static BI *bi_from(i128 v) {
    BI *b = bi_new(4);
    u128 u = v < 0 ? -(u128)v : (u128)v;
    for (int i = 0; i < 4; i++) { b->w[i] = (uint32_t)u; u >>= 32; }
    b->neg = v < 0;
    return bi_trim(b);
}
static int bi_cmpmag(const BI *a, const BI *b) {
    if (a->len != b->len) return a->len < b->len ? -1 : 1;
    for (int i = a->len - 1; i >= 0; i--)
        if (a->w[i] != b->w[i]) return a->w[i] < b->w[i] ? -1 : 1;
    return 0;
}
static BI *bi_add(const BI *a, const BI *b, int negb) {
    int bn = b->neg ^ negb;
    if (a->neg == bn) {
        if (a->len < b->len) { const BI *t = a; a = b; b = t; }
        BI *r = bi_new(a->len + 1);
        uint64_t c = 0;
        for (int i = 0; i < a->len; i++) {
            c += (uint64_t)a->w[i] + (i < b->len ? b->w[i] : 0);
            r->w[i] = (uint32_t)c; c >>= 32;
        }
        r->w[a->len] = (uint32_t)c;
        r->neg = bn;
        return bi_trim(r);
    }
    int s = bi_cmpmag(a, b), neg = a->neg;
    if (s < 0) { const BI *t = a; a = b; b = t; neg = bn; }
    BI *r = bi_new(a->len);
    int64_t c = 0;
    for (int i = 0; i < a->len; i++) {
        c += (int64_t)a->w[i] - (i < b->len ? b->w[i] : 0);
        r->w[i] = (uint32_t)c; c >>= 32;
    }
    r->neg = neg;
    return bi_trim(r);
}
static BI *bi_mul(const BI *a, const BI *b) {
    BI *r = bi_new(a->len + b->len);
    memset(r->w, 0, 4 * (size_t)r->len);
    for (int i = 0; i < a->len; i++) {
        uint64_t c = 0;
        for (int j = 0; j < b->len; j++) {
            c += (uint64_t)a->w[i] * b->w[j] + r->w[i + j];
            r->w[i + j] = (uint32_t)c; c >>= 32;
        }
        r->w[i + b->len] = (uint32_t)c;
    }
    r->neg = a->neg ^ b->neg;
    return bi_trim(r);
}
// Truncated division (Knuth's algorithm D). Remainder has the sign of a.
static BI *bi_divmod(const BI *a, const BI *b, BI **rem) {
    if (bi_cmpmag(a, b) < 0) {
        BI *r = bi_new(a->len);
        memcpy(r->w, a->w, 4 * (size_t)a->len);
        r->neg = a->neg;
        if (rem) *rem = r;
        return bi_new(0);
    }
    int n = b->len, m = a->len - n;
    BI *q = bi_new(m + 1);
    if (n == 1) {
        uint64_t r = 0;
        q->len = a->len;
        for (int i = a->len - 1; i >= 0; i--) {
            r = r << 32 | a->w[i];
            q->w[i] = (uint32_t)(r / b->w[0]); r %= b->w[0];
        }
        if (rem) { *rem = bi_from((i128)r); if (r) (*rem)->neg = a->neg; }
    } else {
        int s = __builtin_clz(b->w[n - 1]);
        BI *u = bi_new(a->len + 1), *v = bi_new(n);
        for (int i = n - 1; i >= 0; i--)
            v->w[i] = b->w[i] << s | (s && i ? b->w[i - 1] >> (32 - s) : 0);
        u->w[a->len] = s ? a->w[a->len - 1] >> (32 - s) : 0;
        for (int i = a->len - 1; i >= 0; i--)
            u->w[i] = a->w[i] << s | (s && i ? a->w[i - 1] >> (32 - s) : 0);
        for (int j = m; j >= 0; j--) {
            uint64_t num = (uint64_t)u->w[j + n] << 32 | u->w[j + n - 1];
            uint64_t qh = num / v->w[n - 1], rh = num % v->w[n - 1];
            while (qh >> 32 || qh * v->w[n - 2] > (rh << 32 | u->w[j + n - 2])) {
                qh--; rh += v->w[n - 1];
                if (rh >> 32) break;
            }
            int64_t borrow = 0; uint64_t carry = 0;
            for (int i = 0; i < n; i++) {
                carry += qh * v->w[i];
                borrow += (int64_t)u->w[i + j] - (uint32_t)carry;
                u->w[i + j] = (uint32_t)borrow;
                borrow >>= 32; carry >>= 32;
            }
            borrow += (int64_t)u->w[j + n] - (int64_t)carry;
            u->w[j + n] = (uint32_t)borrow; borrow >>= 32;
            if (borrow < 0) {
                qh--;
                uint64_t c = 0;
                for (int i = 0; i < n; i++) {
                    c += (uint64_t)u->w[i + j] + v->w[i];
                    u->w[i + j] = (uint32_t)c; c >>= 32;
                }
                u->w[j + n] += (uint32_t)c;
            }
            q->w[j] = (uint32_t)qh;
        }
        if (rem) {
            BI *r = bi_new(n);
            for (int i = 0; i < n; i++)
                r->w[i] = u->w[i] >> s | (s ? (uint32_t)((uint64_t)u->w[i + 1] << (32 - s)) : 0);
            r->neg = a->neg;
            *rem = bi_trim(r);
        }
    }
    q->neg = a->neg ^ b->neg;
    return bi_trim(q);
}
static BI *bi_gcd(BI *a, BI *b) {
    while (b->len) { BI *r; bi_divmod(a, b, &r); a = b; b = r; }
    a->neg = 0;
    return a;
}
static bool bi_fits(const BI *a) { return a->len < 2 || (a->len == 2 && a->w[1] < 0x80000000u); }
static int64_t bi_i64(const BI *a) {
    int64_t v = 0;
    for (int i = a->len - 1; i >= 0; i--) v = v << 32 | a->w[i];
    return a->neg ? -v : v;
}
static double bi_mant(const BI *a, int *e) {
    double m = 0;
    int lo = a->len > 3 ? a->len - 3 : 0;
    for (int i = a->len - 1; i >= lo; i--) m = m * 4294967296.0 + a->w[i];
    *e = lo * 32;
    return a->neg ? -m : m;
}
static char *bi_text(const BI *a) {
    if (!a->len) return "0";
    uint32_t *t = malloc(4 * (size_t)a->len);
    memcpy(t, a->w, 4 * (size_t)a->len);
    int len = a->len, pos = a->len * 10 + 2;
    char *s = dn_alloc((size_t)pos + 1, false);
    s[pos] = 0;
    while (len) {
        uint64_t r = 0;
        for (int i = len - 1; i >= 0; i--) { r = r << 32 | t[i]; t[i] = (uint32_t)(r / 1000000000); r %= 1000000000; }
        while (len && !t[len - 1]) len--;
        for (int k = 0; k < 9 && (len || r); k++) { s[--pos] = (char)('0' + r % 10); r /= 10; }
    }
    free(t);
    if (a->neg) s[--pos] = '-';
    return s + pos;
}

// ---------- fractions ----------
static void widen(Num a, BI **n, BI **d) {
    if (a.d) { *n = bi_from(a.n); *d = bi_from(a.d); }
    else { *n = ((Big *)a.n)->n; *d = ((Big *)a.n)->d; }
}
static Num big_make(BI *n, BI *d) {
    if (!d->len) dn_fail("division by zero");
    if (!(d->len == 1 && d->w[0] == 1 && !d->neg)) {
        BI *g = bi_gcd(n, d);
        // bi_gcd clears the sign of its result, which may be d itself
        int neg = n->neg ^ d->neg;
        if (!(g->len == 1 && g->w[0] == 1)) { BI *q = bi_divmod(d, g, NULL); n = bi_divmod(n, g, NULL); d = q; }
        if (n->len) n->neg = neg;
        d->neg = 0;
    }
    if (bi_fits(n) && bi_fits(d)) return (Num){bi_i64(n), bi_i64(d)};
    Big *b = dn_alloc(sizeof(Big), true);
    b->n = n; b->d = d;
    return (Num){(int64_t)b, 0};
}
static Num small_make(i128 n, i128 d) {
    if (!d) dn_fail("division by zero");
    if (d < 0) { n = -n; d = -d; }
    if (d != 1) {
        u128 a = n < 0 ? -(u128)n : (u128)n, b = (u128)d;
        while (b) {
            if (!(a >> 64) && !(b >> 64)) {
                uint64_t x = (uint64_t)a, y = (uint64_t)b;
                while (y) { uint64_t t = x % y; x = y; y = t; }
                a = x; break;
            }
            u128 t = a % b; a = b; b = t;
        }
        n /= (i128)a; d /= (i128)a;
    }
    if (n <= INT64_MAX && n >= -INT64_MAX && d <= INT64_MAX) return (Num){(int64_t)n, (int64_t)d};
    Big *b = dn_alloc(sizeof(Big), true);
    b->n = bi_from(n); b->d = bi_from(d);
    return (Num){(int64_t)b, 0};
}
__attribute__((noinline)) static Num slow_op(Num a, Num b, int op) {
    if (a.d && b.d) switch (op) {
        case '+': return small_make((i128)a.n * b.d + (i128)b.n * a.d, (i128)a.d * b.d);
        case '-': return small_make((i128)a.n * b.d - (i128)b.n * a.d, (i128)a.d * b.d);
        case '*': return small_make((i128)a.n * b.n, (i128)a.d * b.d);
        default:  return small_make((i128)a.n * b.d, (i128)a.d * b.n);
    }
    BI *an, *ad, *bn, *bd;
    widen(a, &an, &ad); widen(b, &bn, &bd);
    switch (op) {
        case '+': case '-': return big_make(bi_add(bi_mul(an, bd), bi_mul(bn, ad), op == '-'), bi_mul(ad, bd));
        case '*': return big_make(bi_mul(an, bn), bi_mul(ad, bd));
        default:  return big_make(bi_mul(an, bd), bi_mul(ad, bn));
    }
}
#define FAST(name, builtin, op) \
    Num name(Num a, Num b) { \
        int64_t r; \
        if (INTS(a, b) && !builtin(a.n, b.n, &r) && r != INT64_MIN) return (Num){r, 1}; \
        return slow_op(a, b, op); \
    }
FAST(dn_num_add, __builtin_saddl_overflow, '+')
FAST(dn_num_sub, __builtin_ssubl_overflow, '-')
FAST(dn_num_mul, __builtin_smull_overflow, '*')
Num dn_num_div(Num a, Num b) {
    if (INTS(a, b) && b.n && a.n % b.n == 0) return (Num){a.n / b.n, 1};
    return slow_op(a, b, '/');
}
__attribute__((noinline)) static int slow_cmp(Num a, Num b) {
    if (a.d && b.d) {
        i128 l = (i128)a.n * b.d, r = (i128)b.n * a.d;
        return (l > r) - (l < r);
    }
    Num s = slow_op(a, b, '-');
    if (s.d) return (s.n > 0) - (s.n < 0);
    return ((Big *)s.n)->n->neg ? -1 : 1;
}
int dn_num_cmp(Num a, Num b) {
    if (INTS(a, b)) return (a.n > b.n) - (a.n < b.n);
    return slow_cmp(a, b);
}
double dn_num_real(Num a) {
    if (a.d == 1) return (double)a.n;
    if (SMALL(a)) return (double)a.n / (double)a.d;
    int en, ed;
    double n = bi_mant(((Big *)a.n)->n, &en), d = bi_mant(((Big *)a.n)->d, &ed);
    return ldexp(n / d, en - ed);
}
int64_t dn_num_int(Num a) {
    if (__builtin_expect(a.d != 1, 0))
        dn_fail("expected a whole number (of reasonable size), got %s", dn_num_text(a));
    return a.n;
}
char *dn_num_text(Num a) {
    char buf[64];
    if (SMALL(a)) {
        int k = a.d == 1 ? snprintf(buf, sizeof buf, "%ld", a.n) : snprintf(buf, sizeof buf, "%ld/%ld", a.n, a.d);
        return memcpy(dn_alloc((size_t)k + 1, false), buf, (size_t)k + 1);
    }
    Big *b = (Big *)a.n;
    char *n = bi_text(b->n), *d = bi_text(b->d);
    if (!strcmp(d, "1")) return n;
    size_t ln = strlen(n), ld = strlen(d);
    char *s = dn_alloc(ln + ld + 2, false);
    memcpy(s, n, ln); s[ln] = '/'; memcpy(s + ln + 1, d, ld + 1);
    return s;
}
Num dn_num_pow(Num a, Num e) {
    if (e.d != 1)
        dn_fail("%s ^ %s isn't exact: use real(...) or sqrt(...) for fractional powers", dn_num_text(a), dn_num_text(e));
    int64_t k = e.n;
    if (k < 0) { a = dn_num_div((Num){1, 1}, a); k = -k; }
    Num r = {1, 1};
    while (k) {
        if (k & 1) r = dn_num_mul(r, a);
        k >>= 1;
        if (k) a = dn_num_mul(a, a);
    }
    return r;
}
Num dn_num_floor(Num a) {
    if (a.d == 1) return a;
    if (SMALL(a)) { int64_t q = a.n / a.d; return (Num){q - (a.n < 0), 1}; }
    Big *b = (Big *)a.n;
    BI *r, *q = bi_divmod(b->n, b->d, &r);
    if (r->len && b->n->neg) q = bi_add(q, bi_from(1), 1);
    return big_make(q, bi_from(1));
}
Num dn_num_ceil(Num a) { return dn_num_sub((Num){0, 1}, dn_num_floor(dn_num_sub((Num){0, 1}, a))); }
Num dn_num_round(Num a) { return dn_num_floor(dn_num_add(a, (Num){1, 2})); }
Num dn_num_mod(Num a, Num b) {
    if (INTS(a, b) && b.n) { int64_t r = b.n == -1 ? 0 : a.n % b.n; return (Num){r && (r < 0) != (b.n < 0) ? r + b.n : r, 1}; }
    return dn_num_sub(a, dn_num_mul(b, dn_num_floor(dn_num_div(a, b))));
}
Num dn_num_abs(Num a) { return dn_num_cmp(a, (Num){0, 1}) < 0 ? dn_num_sub((Num){0, 1}, a) : a; }
Num dn_num_gcd(Num a, Num b) {
    a = dn_num_abs(a); b = dn_num_abs(b);
    while (dn_num_cmp(b, (Num){0, 1})) { Num t = dn_num_mod(a, b); a = b; b = t; }
    return a;
}
Num dn_num_fact(Num a) {
    int64_t n = dn_num_int(a);
    if (n < 0) dn_fail("factorial of a negative number");
    Num r = {1, 1};
    for (int64_t i = 2; i <= n; i++) r = dn_num_mul(r, (Num){i, 1});
    return r;
}
// Exact k-th root; even roots take the sign of `old`. Used when bonds are solved backwards.
Num dn_num_root(Num a, Num k, Num old) {
    int64_t e = dn_num_int(k);
    double x = dn_num_real(a);
    bool odd = e & 1;
    if (e && !(x < 0 && !odd) && a.d) {
        double p = pow(fabs((double)a.n), 1.0 / (double)e), q = pow((double)a.d, 1.0 / (double)e);
        if (p < 9e15 && q < 9e15) {
            Num r = {llround(p), llround(q)};
            if (r.d && a.n < 0) r.n = -r.n;
            if (r.d && !dn_num_cmp(dn_num_pow(r, k), a)) {
                if (!odd && dn_num_cmp(old, (Num){0, 1}) < 0) r.n = -r.n;
                return r;
            }
        }
    }
    dn_fail("the exact root number %ld of %s doesn't exist: declare the variable as real", e, dn_num_text(a));
}
Num dn_num_parse(const char *s) {
    Num r = {0, 1}, ten = {10, 1};
    int neg = 0; int64_t scale = 0; bool any = false, dot = false;
    const char *p = s;
    while (*p == ' ' || *p == '\t') p++;
    if (*p == '-') { neg = 1; p++; }
    for (; (*p >= '0' && *p <= '9') || (*p == '.' && !dot); p++) {
        if (*p == '.') { dot = true; continue; }
        r = dn_num_add(dn_num_mul(r, ten), (Num){*p - '0', 1});
        any = true;
        if (dot) scale--;
    }
    if (any && (*p == 'e' || *p == 'E')) { char *end; scale += strtol(p + 1, &end, 10); p = end; }
    if (scale) r = dn_num_mul(r, dn_num_pow(ten, (Num){scale, 1}));
    if (any && *p == '/') { r = dn_num_div(r, dn_num_parse(p + 1)); p += strlen(p); }
    while (*p == ' ' || *p == '\n' || *p == '\r') p++;
    if (!any || *p) dn_fail("\"%s\" isn't a number", s);
    return neg ? dn_num_sub((Num){0, 1}, r) : r;
}
Num dn_num_of_real(double x) {   // the exact value of a real, used by floor/ceil/round
    if (!isfinite(x)) dn_fail("%g can't be made exact", x);
    if (fabs(x) < 9e15 && x == (double)(int64_t)x) return (Num){(int64_t)x, 1};
    int e;
    double m = frexp(x, &e);
    Num r = {(int64_t)ldexp(m, 53), 1};
    return dn_num_mul(r, dn_num_pow((Num){2, 1}, (Num){e - 53, 1}));
}
