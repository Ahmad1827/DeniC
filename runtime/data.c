// Structs, enums, maps, complex numbers, text tools and files.
// Included by all.c after rt.c, whose helpers it uses.
#include <complex.h>
#undef I
#undef CMPLX
#define CMPLX(x, y) __builtin_complex((double)(x), (double)(y))
#include <ctype.h>
#include <errno.h>
#include <sys/stat.h>

// A struct or enum value is an array of slots: slot 0 holds the variant number, then the fields.
typedef struct { void *rule; const int *fields; int n; } FieldRule;   // a bond between fields, see bond.c
typedef struct { const char *name; int n; const char **fields, **descs; FieldRule *rules; int nrules; int64_t bonded; } Variant;
typedef struct { Variant *v; int n; } TypeInfo;
static TypeInfo *types;
static int ntypes;
static struct Art *art_new(int64_t w, int64_t h), *art_copy(const struct Art *a);     // art.c
static bool art_eq(const struct Art *a, const struct Art *b);

// Called once per variant (field == NULL) and once per field, before the program starts.
void dn_type_add(int type, const char *variant, const char *field, const char *desc) {
    if (type >= ntypes) {
        types = realloc(types, sizeof *types * (size_t)(type + 1));
        memset(types + ntypes, 0, sizeof *types * (size_t)(type + 1 - ntypes));
        ntypes = type + 1;
    }
    TypeInfo *t = &types[type];
    if (!field) {
        t->v = realloc(t->v, sizeof(Variant) * (size_t)(t->n + 1));
        t->v[t->n++] = (Variant){.name = variant};
        return;
    }
    Variant *v = &t->v[t->n - 1];
    v->fields = realloc(v->fields, 8 * (size_t)(v->n + 1)); v->descs = realloc(v->descs, 8 * (size_t)(v->n + 1));
    v->fields[v->n] = field; v->descs[v->n++] = desc;
}
static Variant *variant_of(const Slot *s, const char *desc) { return &types[atoi(desc + 1)].v[s[0].n.n]; }
void *dn_struct(int fields) { return dn_alloc(16 * (size_t)(fields + 1), true); }

// ---------- maps: insertion order in keys/vals, plus a hash index ----------
typedef struct Map { int64_t len; List *keys, *vals; int64_t *index, cap; } Map;
Map *dn_map(const char *desc) {
    Map *m = dn_alloc(sizeof(Map), true);
    m->keys = dn_list(0, desc + 1); m->vals = dn_list(0, desc + 2);
    return m;
}
static uint64_t hash_key(const void *k, char kind) {
    uint64_t h = 1469598103934665603ull;
    if (kind == 'n' && ((const Num *)k)->d) { const Num *n = k; h = ((uint64_t)n->n * 0x9E3779B97F4A7C15ull) ^ (uint64_t)n->d; return h ^ h >> 29; }
    const char *s = kind == 'n' ? dn_num_text(*(const Num *)k) : *(char *const *)k;
    for (; *s; s++) h = (h ^ (unsigned char)*s) * 1099511628211ull;
    return h ^ h >> 29;
}
static int64_t *map_cell(const Map *m, const void *k, char kind) {
    uint64_t mask = (uint64_t)m->cap - 1, h = hash_key(k, kind) & mask;
    while (m->index[h] && slot_cmp(m->keys->data + (size_t)(m->index[h] - 1) * stride(kind), k, kind)) h = (h + 1) & mask;
    return &m->index[h];
}
static void map_index(Map *m, char kind, int64_t cap) {
    m->cap = cap;
    m->index = dn_alloc(8 * (size_t)cap, false);
    for (int64_t i = 0; i < m->keys->len; i++) *map_cell(m, m->keys->data + (size_t)i * stride(kind), kind) = i + 1;
}
void *dn_map_find(const Map *m, const Slot *k, const char *desc) {
    if (!m->len) return NULL;
    int64_t i = *map_cell(m, k, desc[1]);
    return i ? m->vals->data + (size_t)(i - 1) * stride(desc[2]) : NULL;
}
void *dn_map_at(const Map *m, const Slot *k, const char *desc) {
    void *v = dn_map_find(m, k, desc);
    char kd[2] = {desc[1], 0};
    if (!v) dn_fail("the map has no key %s; use get(key, default) if it may be missing", dn_text_of(k, kd));
    return v;
}
void dn_zero(void *slot, const char *desc);
void *dn_map_put(Map *m, const Slot *k, const char *desc) {
    void *v = dn_map_find(m, k, desc);
    if (v) return v;
    if (!m->keys) { Map *e = dn_map(desc); *m = *e; }
    if ((m->len + 1) * 2 > m->cap) map_index(m, desc[1], m->cap ? m->cap * 2 : 8);
    int64_t *cell = map_cell(m, k, desc[1]);
    memcpy(dn_list_push(m->keys, desc + 1), k, stride(desc[1]));
    *cell = ++m->len;
    v = dn_list_push(m->vals, desc + 2);
    dn_zero(v, desc + 2);
    return v;
}
static void list_cut(List *l, int64_t i, size_t s) { memmove(l->data + (size_t)i * s, l->data + (size_t)(i + 1) * s, (size_t)(--l->len - i) * s); }
void dn_map_remove(Map *m, const Slot *k, const char *desc) {
    if (!dn_map_find(m, k, desc)) return;
    int64_t i = *map_cell(m, k, desc[1]) - 1;
    list_cut(m->keys, i, stride(desc[1])); list_cut(m->vals, i, stride(desc[2]));
    m->len--;
    map_index(m, desc[1], m->cap);
}
void dn_list_remove(List *l, int64_t i, const char *desc) { dn_list_at(l, i, 1); list_cut(l, i, stride(*desc)); }
List *dn_map_keys(const Map *m, const char *desc) { return m->keys ? dn_list_copy(m->keys, desc + 1) : dn_list(0, desc + 1); }
List *dn_map_vals(const Map *m, const char *desc) { return m->vals ? dn_list_copy(m->vals, desc + 2) : dn_list(0, desc + 2); }

// ---------- generic copy, equality, default values, printing ----------
void *dn_copy(const void *p, const char *desc) {
    if (*desc == '[') return dn_list_copy(p, desc + 1);
    if (*desc == 'a') return art_copy(p);
    if (*desc == '{') {
        const Map *a = p; Map *m = dn_map(desc);
        if (!a->len) return m;
        m->keys = dn_list_copy(a->keys, desc + 1); m->vals = dn_list_copy(a->vals, desc + 2);
        m->len = a->len; m->cap = a->cap;
        m->index = dn_alloc(8 * (size_t)a->cap, false);
        memcpy(m->index, a->index, 8 * (size_t)a->cap);
        return m;
    }
    const Slot *s = p;
    Variant *v = variant_of(s, desc);
    Slot *r = dn_struct(v->n);
    memcpy(r, s, 16 * (size_t)(v->n + 1));
    for (int i = 0; i < v->n; i++) if (is_ref(*v->descs[i])) r[i + 1].l = dn_copy(s[i + 1].l, v->descs[i]);
    return r;
}
static bool slot_eq(const void *a, const void *b, const char *desc);
bool dn_eq(const void *a, const void *b, const char *desc) {
    if (*desc == '[') return dn_list_eq(a, b, desc + 1);
    if (*desc == 'a') return art_eq(a, b);
    if (*desc == '{') {
        const Map *x = a, *y = b;
        if (x->len != y->len) return false;
        for (int64_t i = 0; i < x->len; i++) {
            void *v = dn_map_find(y, (Slot *)(x->keys->data + (size_t)i * stride(desc[1])), desc);
            if (!v || !slot_eq(v, x->vals->data + (size_t)i * stride(desc[2]), desc + 2)) return false;
        }
        return true;
    }
    const Slot *x = a, *y = b;
    if (x[0].n.n != y[0].n.n || (uint32_t)x[0].n.d != (uint32_t)y[0].n.d) return false;   // low half: fields without a value
    Variant *v = variant_of(x, desc);
    for (int i = 0; i < v->n; i++) if (!slot_eq(&x[i + 1], &y[i + 1], v->descs[i])) return false;
    return true;
}
static bool slot_eq(const void *a, const void *b, const char *desc) {
    return is_ref(*desc) ? dn_eq(*(void *const *)a, *(void *const *)b, desc) : slot_cmp(a, b, *desc) == 0;
}
void dn_struct_made(Slot *s, const char *desc, int64_t given);   // bond.c
void dn_zero(void *slot, const char *desc) {
    switch (*desc) {
        case 'n': *(Num *)slot = (Num){0, 1}; break;
        case 'r': *(double *)slot = 0; break;
        case 'b': *(bool *)slot = false; break;
        case 't': *(char **)slot = ""; break;
        case 'v': case 'c': *(Vec2 *)slot = (Vec2){0, 0}; break;
        case 'k': *(Num *)slot = (Num){0, 0}; break;     // transparent
        case 'm': *(Mat **)slot = mat_new(0, 0); break;
        case 'a': *(struct Art **)slot = art_new(0, 0); break;
        case '[': *(List **)slot = dn_list(0, desc + 1); break;
        case '{': *(Map **)slot = dn_map(desc); break;
        default: {
            Variant *v = &types[atoi(desc + 1)].v[0];
            Slot *s = dn_struct(v->n);
            s[0].n = (Num){0, 1};
            for (int i = 0; i < v->n; i++) dn_zero(&s[i + 1], v->descs[i]);
            if (v->nrules) dn_struct_made(s, desc, 0);
            *(Slot **)slot = s;
        }
    }
}
void *dn_zero_ref(const char *desc) { Slot s; dn_zero(&s, desc); return s.l; }
static char *struct_text(const Slot *s, const char *desc) {
    Variant *v = variant_of(s, desc);
    if (!v->n) return (char *)v->name;
    char **p = dn_alloc(8 * (size_t)v->n, true);
    for (int i = 0; i < v->n; i++) p[i] = dn_concat(dn_concat(v->fields[i], ": "), (s[0].n.d >> (i + 1)) & 1 ? "?" : dn_text_of(&s[i + 1], v->descs[i]));
    return joined(dn_concat(v->name, "("), ")", p, v->n);
}
static char *map_text(const Map *m, const char *desc) {
    char **p = dn_alloc(8 * (size_t)m->len, true), kd[2] = {desc[1], 0};
    for (int64_t i = 0; i < m->len; i++)
        p[i] = dn_concat(dn_concat(dn_text_of(m->keys->data + (size_t)i * stride(desc[1]), kd), ": "), dn_text_of(m->vals->data + (size_t)i * stride(desc[2]), desc + 2));
    return joined("{", "}", p, m->len);
}

// ---------- complex numbers (stored as Vec2) ----------
static double complex cx(Vec2 a) { return CMPLX(a.x, a.y); }
static Vec2 uncx(double complex z) { return (Vec2){creal(z), cimag(z)}; }
Vec2 dn_c_op(Vec2 a, Vec2 b, int op) {
    switch (op) {
        case '+': return (Vec2){a.x + b.x, a.y + b.y};
        case '-': return (Vec2){a.x - b.x, a.y - b.y};
        case '*': return (Vec2){a.x * b.x - a.y * b.y, a.x * b.y + a.y * b.x};
        case '/': return b.y == 0 ? (Vec2){a.x / b.x, a.y / b.x} : uncx(cx(a) / cx(b));
        default: break;
    }
    if (b.y == 0 && b.x == floor(b.x) && fabs(b.x) <= 1024) {   // whole powers stay as precise as possible
        int k = (int)fabs(b.x);
        Vec2 r = {1, 0};
        for (; k; k >>= 1) { if (k & 1) r = dn_c_op(r, a, '*'); a = dn_c_op(a, a, '*'); }
        return b.x < 0 ? dn_c_op((Vec2){1, 0}, r, '/') : r;
    }
    return uncx(cpow(cx(a), cx(b)));
}
Vec2 dn_c_fn(Vec2 a, int f) {
    double complex z = cx(a);
    switch (f) { case 'e': return uncx(cexp(z)); case 'l': return uncx(clog(z)); case 'q': return uncx(csqrt(z)); case 's': return uncx(csin(z)); case 'c': return uncx(ccos(z)); default: return uncx(ctan(z)); }
}
static char *complex_text(Vec2 a) {
    if (a.y == 0) return dn_real_text(a.x);
    double y = fabs(a.y);
    char *im = y == 1 ? "i" : dn_concat(dn_real_text(y), "i");
    if (a.x == 0) return a.y < 0 ? dn_concat("-", im) : im;
    return dn_concat(dn_concat(dn_real_text(a.x), a.y < 0 ? " - " : " + "), im);
}
List *dn_list_complex(const List *l) {
    List *r = dn_list(l->len, "c");
    for (int64_t i = 0; i < l->len; i++) ((Vec2 *)r->data)[i] = (Vec2){((double *)l->data)[i], 0};
    return r;
}
static void fft(const Vec2 *a, Vec2 *out, int64_t n, int64_t step, double sign) {
    if (n == 1) { *out = *a; return; }
    if (n % 2) {   // odd sizes: the plain definition
        for (int64_t k = 0; k < n; k++) {
            double complex s = 0;
            for (int64_t j = 0; j < n; j++) s += cx(a[j * step]) * cexp(CMPLX(0, sign * 2 * M_PI * (double)(j * k % n) / (double)n));
            out[k] = uncx(s);
        }
        return;
    }
    int64_t h = n / 2;
    fft(a, out, h, step * 2, sign); fft(a + step, out + h, h, step * 2, sign);
    for (int64_t k = 0; k < h; k++) {
        double complex e = cx(out[k]), o = cx(out[k + h]) * cexp(CMPLX(0, sign * 2 * M_PI * (double)k / (double)n));
        out[k] = uncx(e + o); out[k + h] = uncx(e - o);
    }
}
List *dn_fft(const List *a, bool inverse) {
    List *r = dn_list(a->len, "c");
    if (!a->len) return r;
    fft((Vec2 *)a->data, (Vec2 *)r->data, a->len, 1, inverse ? 1 : -1);
    if (inverse) for (int64_t i = 0; i < a->len; i++) { ((Vec2 *)r->data)[i].x /= (double)a->len; ((Vec2 *)r->data)[i].y /= (double)a->len; }
    return r;
}
static int by_root(const void *a, const void *b) {
    const Vec2 *x = a, *y = b;
    if (fabs(x->x - y->x) > 1e-9) return x->x < y->x ? -1 : 1;
    return (x->y > y->y) - (x->y < y->y);
}
// All roots of c[0] x^n + ... + c[n], by the Durand-Kerner method.
List *dn_roots(const List *c) {
    const double *a = (double *)c->data;
    int64_t n = c->len;
    while (n && *a == 0) { a++; n--; }
    if (n < 2) dn_fail("roots needs a polynomial that contains x, for example roots([1, 0, -4]) for x^2 - 4");
    n--;
    List *r = dn_list(n, "c");
    Vec2 *z = (Vec2 *)r->data;
    double size = 0;
    for (int64_t i = 1; i <= n; i++) size = fmax(size, fabs(a[i] / a[0]));
    for (int64_t i = 0; i < n; i++) z[i] = uncx((1 + size) * 0.5 * cexp(CMPLX(0, 2 * M_PI * (double)i / (double)n + 0.4)));
    for (int it = 0; it < 2000; it++) {
        double moved = 0;
        for (int64_t i = 0; i < n; i++) {
            double complex x = cx(z[i]), p = 1, q = 1;
            for (int64_t k = 1; k <= n; k++) p = p * x + a[k] / a[0];
            for (int64_t j = 0; j < n; j++) if (j != i) q *= x - cx(z[j]);
            if (q == 0) q = 1e-30;
            double complex d = p / q;
            z[i] = uncx(x - d);
            moved = fmax(moved, cabs(d) / fmax(1, cabs(x)));
        }
        if (moved < 1e-15) break;
    }
    for (int64_t i = 0; i < n; i++) {   // remove rounding dust
        double s = 1e-9 * fmax(1, hypot(z[i].x, z[i].y));
        if (fabs(z[i].y) < s) z[i].y = 0;
        if (fabs(z[i].x) < s) z[i].x = 0;
    }
    qsort(z, (size_t)n, sizeof *z, by_root);
    return r;
}

// ---------- lists ----------
int64_t dn_list_find(const List *l, const Slot *x, const char *desc) {
    for (int64_t i = 0; i < l->len; i++) if (slot_eq(l->data + (size_t)i * stride(*desc), x, desc)) return i;
    return -1;
}
List *dn_list_slice(const List *l, int64_t a, int64_t b, const char *desc) {
    if (a < 0 || b < a || b > l->len) dn_fail("slice(%ld, %ld) is outside the list (it has %ld items)", a, b, l->len);
    List v = {b - a, b - a, l->data + (size_t)a * stride(*desc)};
    return dn_list_copy(&v, desc);
}
List *dn_list_reverse(const List *l, const char *desc) {
    List *r = dn_list_copy(l, desc);
    size_t s = stride(*desc); char t[16];
    for (int64_t i = 0, j = l->len - 1; i < j; i++, j--) {
        char *x = r->data + (size_t)i * s, *y = r->data + (size_t)j * s;
        memcpy(t, x, s); memcpy(x, y, s); memcpy(y, t, s);
    }
    return r;
}
static void sort_idx(int64_t *a, int64_t *tmp, int64_t n, const char *keys, char kd) {   // stable
    if (n < 2) return;
    int64_t m = n / 2, i = 0, j = m, k = 0;
    sort_idx(a, tmp, m, keys, kd); sort_idx(a + m, tmp, n - m, keys, kd);
    while (i < m || j < n) tmp[k++] = j == n || (i < m && slot_cmp(keys + (size_t)a[i] * stride(kd), keys + (size_t)a[j] * stride(kd), kd) <= 0) ? a[i++] : a[j++];
    memcpy(a, tmp, 8 * (size_t)n);
}
List *dn_sort_by(const List *l, const char *desc, const List *keys, const char *kd) {
    int64_t *ix = dn_alloc(16 * (size_t)l->len, false);
    for (int64_t i = 0; i < l->len; i++) ix[i] = i;
    sort_idx(ix, ix + l->len, l->len, keys->data, *kd);
    List *r = dn_list(l->len, desc);
    size_t s = stride(*desc);
    for (int64_t i = 0; i < l->len; i++) memcpy(r->data + (size_t)i * s, l->data + (size_t)ix[i] * s, s);
    return dn_list_copy(r, desc);
}

// ---------- text ----------
static char *text_n(const char *s, size_t n) { char *r = dn_alloc(n + 1, false); memcpy(r, s, n); return r; }
static void push_text(List *l, char *s) { *(char **)dn_list_push(l, "t") = s; }
static size_t char_len(const char *s) { size_t n = 1; while ((s[n] & 0xC0) == 0x80) n++; return n; }
List *dn_text_split(const char *s, const char *sep) {
    List *l = dn_list(0, "t");
    size_t n = strlen(sep);
    if (!n) { for (; *s; ) { size_t k = char_len(s); push_text(l, text_n(s, k)); s += k; } return l; }
    for (const char *p; (p = strstr(s, sep)); s = p + n) push_text(l, text_n(s, (size_t)(p - s)));
    push_text(l, text_n(s, strlen(s)));
    return l;
}
char *dn_text_join(const List *l, const char *sep) {
    size_t n = 1, k = strlen(sep);
    for (int64_t i = 0; i < l->len; i++) n += strlen(((char **)l->data)[i]) + k;
    char *r = dn_alloc(n, false), *p = r;
    for (int64_t i = 0; i < l->len; i++) { if (i) p = stpcpy(p, sep); p = stpcpy(p, ((char **)l->data)[i]); }
    return r;
}
char *dn_text_trim(const char *s) {
    while (isspace((unsigned char)*s)) s++;
    size_t n = strlen(s);
    while (n && isspace((unsigned char)s[n - 1])) n--;
    return text_n(s, n);
}
char *dn_text_case(const char *s, bool up) {
    char *r = text_n(s, strlen(s));
    for (char *p = r; *p; p++) if (!(*p & 0x80)) *p = (char)(up ? toupper(*p) : tolower(*p));
    return r;
}
char *dn_text_replace(const char *s, const char *a, const char *b) {
    if (!*a) dn_fail("replace: the text to look for is empty");
    return dn_text_join(dn_text_split(s, a), b);
}
int64_t dn_text_find(const char *s, const char *x) {
    const char *p = strstr(s, x);
    int64_t n = 0;
    if (!p) return -1;
    for (; s < p; s++) n += (*s & 0xC0) != 0x80;
    return n;
}
bool dn_text_edge(const char *s, const char *x, bool end) {
    size_t n = strlen(s), k = strlen(x);
    return k <= n && !memcmp(end ? s + n - k : s, x, k);
}
char *dn_text_slice(const char *s, int64_t a, int64_t b) {
    int64_t n = dn_text_len(s);
    if (a < 0 || b < a || b > n) dn_fail("slice(%ld, %ld) is outside the text (it has %ld characters)", a, b, n);
    b -= a;
    while (a--) s += char_len(s);
    const char *e = s;
    while (b--) e += char_len(e);
    return text_n(s, (size_t)(e - s));
}
char *dn_text_reverse(const char *s) { return dn_text_join(dn_list_reverse(dn_text_split(s, ""), "t"), ""); }

// ---------- files, arguments, time ----------
static int prog_argc; static char **prog_argv;
List *dn_args(void) { List *l = dn_list(0, "t"); for (int i = 1; i < prog_argc; i++) push_text(l, prog_argv[i]); return l; }
double dn_clock(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec / 1e9; }
char *dn_read_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) dn_fail("can't open %s: %s", path, strerror(errno));
    size_t cap = 65536, n = 0, k; char *b = malloc(cap);
    while ((k = fread(b + n, 1, cap - n, f))) { n += k; if (n == cap && !(b = realloc(b, cap *= 2))) dn_fail("%s is too big", path); }
    if (ferror(f)) dn_fail("can't read %s: %s", path, strerror(errno));
    fclose(f);
    if (memchr(b, 0, n)) dn_fail("%s isn't a text file", path);
    char *r = text_n(b, n);
    free(b);
    return r;
}
void dn_write_file(const char *path, const char *s, bool append) {
    FILE *f = fopen(path, append ? "ab" : "wb");
    if (!f) dn_fail("can't write %s: %s", path, strerror(errno));
    size_t n = strlen(s);
    if (fwrite(s, 1, n, f) != n || fclose(f)) dn_fail("can't write %s: %s", path, strerror(errno));
}
bool dn_file_exists(const char *path) { struct stat st; return !stat(path, &st); }
