// Bonds, wishes, limits, time and memory.
// A Cell is a variable that is bonded, remembered or explained. Every change to cells goes through move().
#include "rt.h"
#include <string.h>

typedef struct Cell Cell;
typedef struct Bond Bond;
enum { EQUAL, LIMIT, WISH, RATE };                                   // Bond.kind; codegen.c uses the same numbers
enum { BY_NOBODY, BY_SET, BY_BOND, BY_FLOW, BY_WISH, BY_LIMIT };     // Cause.how
// Why a cell has its value. `limit` stopped the change on its way to `asked`.
typedef struct { int how, line, n; Bond *bond, **all, *limit; Slot asked; } Cause;
typedef struct { Slot val; bool known, given; uint64_t moved; Cause why; } State;
typedef struct { Cell **cells; State *old; int n; } Snapshot;
typedef struct { State own; Snapshot *snap; uint64_t tx; } Past;
struct Cell {
    Slot val;            // must stay first: solvers receive Cell** as Slot**
    bool known;          // offset 16, read directly by compiled code
    bool given;          // set by the program, not worked out
    bool constant, remember;
    int nbonds, capbonds, slot;
    const char *name, *desc;
    Bond **bonds;
    Past *past;
    int64_t npast, cappast, limit, shared;   // shared: an imagined future comes back to this many entries of `past`
    uint64_t seen, fixed, changed, moved;
    Cause why;
    int nmirrors; struct Links *links;               // for art
};
_Static_assert(sizeof(Cell) <= 256 && offsetof(Cell, known) == 16, "layout used by codegen.c");
typedef struct {
    void (**solve)(Cell **);     // one per variable; NULL if it can't be solved for it
    bool (*check)(Cell **);
    void (*resid)(Cell **, Slot *);   // left - right, for solving several bonds together; the speed, for RATE
    int kind;
    char rkind;                  // what resid gives: 'n', 'r', 'v' or 'c'
    int lhs, line;               // lhs: variable alone on the left side, or -1
    const char *text;
    int pic;                     // a bond about pictures: see "living pictures"
    void (*pixel)(Cell **, int64_t x, int64_t y, void *out);
} Rule;
struct Bond {
    Rule r;
    Cell **vars;
    int n, slot;
    uint64_t id, seen, used, fresh;
};
// Each thread has its own: divide may build bonded structs in parallel.
static _Thread_local uint64_t stamp, tx, bond_id;

#define NEW(type, n) ((type *)dn_alloc(sizeof(type) * (size_t)((n) ? (n) : 1), true))
#define TEMP(type, n) ((type *)scratch(sizeof(type) * (size_t)((n) ? (n) : 1)))   // valid until pool_used is set back
static void cell_setup(Cell *c, const char *name, const char *desc) {
    memset(c, 0, sizeof *c);
    c->name = name; c->desc = desc;
    if (*desc == 'n') c->val.n.d = 1;
    if (*desc == 't') c->val.t = "";
}
void dn_cell_init(Cell *c, const char *name, bool remember, int64_t limit, const char *desc) {
    cell_setup(c, name, desc);
    c->remember = remember; c->limit = limit;
}
void dn_const_cell(Cell *c, const Slot *v, const char *name, const char *desc) {
    cell_setup(c, name, desc);
    c->val = *v; c->known = c->constant = true;
}
_Noreturn void dn_unknown(const char *name) { dn_fail("%s has no value yet", name); }

// ---------- groups: everything connected through bonds ----------
typedef struct { Cell **c; int n; Bond **b; int nb; bool draft; } Group;   // draft: pictures can wait, nobody looks yet
static Group group_of(Cell *c) {
    Group g = {0};
    int cc = 8, cb = 8;
    g.c = NEW(Cell *, cc); g.b = NEW(Bond *, cb);
    uint64_t s = ++stamp;
    c->seen = s; g.c[g.n++] = c;
    for (int i = 0; i < g.n; i++)
        for (int j = 0; j < g.c[i]->nbonds; j++) {
            Bond *b = g.c[i]->bonds[j];
            if (b->seen == s) continue;
            b->seen = s;
            if (g.nb == cb) { Bond **t = NEW(Bond *, cb * 2); memcpy(t, g.b, 8 * (size_t)cb); g.b = t; cb *= 2; }
            g.b[g.nb++] = b;
            for (int k = 0; k < b->n; k++) {
                Cell *v = b->vars[k];
                if (v->constant || v->seen == s) continue;
                v->seen = s;
                if (g.n == cc) { Cell **t = NEW(Cell *, cc * 2); memcpy(t, g.c, 8 * (size_t)cc); g.c = t; cc *= 2; }
                g.c[g.n++] = v;
            }
        }
    return g;
}
static State state_of(const Cell *c) { return (State){c->val, c->known, c->given, c->moved, c->why}; }
static void set_state(Cell *c, const State *s) { c->val = s->val; c->known = s->known; c->given = s->given; c->moved = s->moved; c->why = s->why; }
static State *save_states(Group g) {
    State *s = NEW(State, g.n);
    for (int i = 0; i < g.n; i++) s[i] = state_of(g.c[i]);
    return s;
}
static State *temp_states(Group g) {
    State *s = TEMP(State, g.n);
    for (int i = 0; i < g.n; i++) s[i] = state_of(g.c[i]);
    return s;
}
static void restore(Group g, const State *s) { for (int i = 0; i < g.n; i++) set_state(g.c[i], &s[i]); }

// ---------- solving one bond, or several together ----------
static void worked_out(Cell *t, uint64_t s, Cause why) {
    t->known = true; t->given = false;
    t->fixed = t->changed = s; t->moved = tx;
    t->why = why;
}

// ---------- living pictures ----------
// These bonds hold for every pixel at once. vars[0] is the art on the left; it follows the others.
enum { INKS = 1,      // its pixels show the current colors of the variables they were painted with
       PLACES,        // art[x, y] == other[.., ..], where vars[1] is the other one. Works both ways
       PIXELS,        // art[x, y] == any color
       MIRROR };      // art[x, y] == the same art[.., ..]: those pixels are always the same
typedef struct Links { Slot *used; int64_t w, h, next[]; } Links;     // rings of mirrored pixels. used: the variables of the mirrors then

static Num color_in(const Cell *c) { return *c->desc == 't' ? dn_color(c->val.t) : c->val.n; }
static bool same_pixel(Pixel a, Pixel b) { return a.rgba == b.rgba && a.ink == b.ink; }
static Pixel wanted(const Bond *b, int64_t x, int64_t y) {
    if (b->r.pic == PLACES) { int64_t at[2]; b->r.pixel(b->vars, x, y, at); return pixel_at(b->vars[1]->val.a, at[0], at[1]); }
    Num c;
    b->r.pixel(b->vars, x, y, &c);
    return (Pixel){dn_color_rgba(c), 0};
}
static Art *with_inks(const Bond *b, Art *a) {     // the same art if nothing changes, otherwise a new one
    Art *r = a;
    for (int k = 1; k < b->n; k++) {
        if (!b->vars[k]->known) continue;
        Pixel p = {dn_color_rgba(color_in(b->vars[k])), ink_of(b->vars[k]->name)};
        for (int64_t i = 0; i < a->w * a->h; i++) if (r->px[i].ink == p.ink && r->px[i].rgba != p.rgba) { if (r == a) r = art_copy(a); r->px[i] = p; }
    }
    return r;
}
static Art *art_fit(Cell *c, const Art *old, Art *a);
static Art *worked_art(const Bond *b) {    // what the art on the left should be
    Art *a = b->vars[0]->val.a;
    if (b->r.pic == INKS) return with_inks(b, a);
    if (b->r.pic == MIRROR) return art_fit(b->vars[0], NULL, a);
    Art *r = art_new(a->w, a->h);
    for (int64_t y = 0; y < a->h; y++) for (int64_t x = 0; x < a->w; x++) r->px[y * a->w + x] = wanted(b, x, y);
    return r;
}
static bool holds(const Bond *b) {
    if (!b->r.pic) return b->r.check(b->vars);
    Art *a = b->vars[0]->val.a;
    if (b->r.pic == INKS || b->r.pic == MIRROR) return worked_art(b) == a;
    for (int64_t y = 0; y < a->h; y++) for (int64_t x = 0; x < a->w; x++) if (!same_pixel(wanted(b, x, y), a->px[y * a->w + x])) return false;
    return true;
}
static int64_t ring_root(int64_t *up, int64_t i) { while (up[i] != i) i = up[i] = up[up[i]]; return i; }
static Bond *next_mirror(const Cell *c, int *i) {     // mirrors of this art, except those that wait for a value
    while (*i < c->nbonds) {
        Bond *b = c->bonds[(*i)++];
        bool ready = b->r.pic == MIRROR && b->vars[0] == c;
        for (int k = 1; k < b->n && ready; k++) ready = b->vars[k]->known;
        if (ready) return b;
    }
    return NULL;
}
static Slot *mirror_vars(const Cell *c, const Slot *same_as) {     // NULL if they are as before
    int n = 0; bool same = same_as != NULL;
    for (int i = 0; i < c->nbonds; i++) if (c->bonds[i]->r.pic == MIRROR && c->bonds[i]->vars[0] == c) n += c->bonds[i]->n;
    Slot *s = NEW(Slot, n);
    n = 0;
    for (int i = 0; i < c->nbonds; i++) if (c->bonds[i]->r.pic == MIRROR && c->bonds[i]->vars[0] == c) for (int k = 0; k < c->bonds[i]->n; k++, n++) {
        const Cell *v = c->bonds[i]->vars[k];
        if (k) s[n] = v->val; else s[n].n.n = c->nmirrors;
        same = same && !memcmp(&s[n], &same_as[n], sizeof(Slot));
    }
    return same ? NULL : s;
}
static void link_pixels(Cell *c, Art *a, Slot *used) {
    Links *l = dn_alloc(sizeof(Links) + 8 * (size_t)(a->w * a->h), true);
    int64_t *up = dn_alloc(8 * (size_t)(a->w * a->h) + 8, false);
    l->w = a->w; l->h = a->h; l->used = used;
    for (int64_t i = 0; i < a->w * a->h; i++) l->next[i] = up[i] = i;
    Slot was = c->val;
    c->val.a = a;       // the bond may ask for its width
    int next = 0;
    for (Bond *m; (m = next_mirror(c, &next));) for (int64_t y = 0; y < a->h; y++) for (int64_t x = 0; x < a->w; x++) {
        int64_t at[2], i = y * a->w + x, j;
        m->r.pixel(m->vars, x, y, at);
        if (!inside(a, at[0], at[1])) continue;
        j = at[1] * a->w + at[0];
        if (ring_root(up, i) == ring_root(up, j)) continue;
        up[ring_root(up, i)] = ring_root(up, j);
        int64_t t = l->next[i]; l->next[i] = l->next[j]; l->next[j] = t;     // joins two rings
    }
    c->val = was;
    c->links = l;
}
// An art on its way into a variable: named pixels take the current colors, and mirrored pixels follow the one that changed.
static Art *art_fit(Cell *c, const Art *old, Art *a) {
    for (int i = 0; i < c->nbonds; i++) if (c->bonds[i]->r.pic == INKS && c->bonds[i]->vars[0] == c) a = with_inks(c->bonds[i], a);
    if (!c->nmirrors) return a;
    bool sized = c->links && c->links->w == a->w && c->links->h == a->h;
    Slot *used = mirror_vars(c, sized ? c->links->used : NULL);
    if (used) { link_pixels(c, a, used); old = NULL; }
    if (old && (old->w != a->w || old->h != a->h)) old = NULL;
    const int64_t *next = c->links->next;
    Art *r = a;
    for (int64_t i = 0; i < a->w * a->h; i++) {
        int64_t best = i, j = i; int score = -1; bool first = true, same = true;
        do {
            int now = 2 * (!old || !same_pixel(old->px[j], a->px[j])) + !blank(a->px[j]);     // new paint, erased, old paint, empty
            if (now > score) { score = now; best = j; }
            first &= j >= i; same &= same_pixel(a->px[j], a->px[i]);
        } while (first && (j = next[j]) != i);
        if (!first || same) continue;      // each ring once, from its first pixel
        if (r == a) r = art_copy(a);
        j = i;
        do r->px[j] = a->px[best]; while ((j = next[j]) != i);
    }
    return r;
}
static void put_value(Cell *c, Slot v) {
    if (*c->desc == 'a') v.a = art_fit(c, c->known ? c->val.a : NULL, v.a);
    c->val = v;
}
static void follow_art(Bond *b, uint64_t s) {      // the art on the left follows
    Cell *t = b->vars[0];
    Art *a = t->val.a, *r = worked_art(b);
    if (r == a || (r->w == a->w && r->h == a->h && !memcmp(r->px, a->px, art_size(a)))) { t->fixed = b->used = s; return; }     // nothing to see
    put_value(t, (Slot){.a = r});
    worked_out(t, s, (Cause){.how = BY_BOND, .bond = b, .n = 1});
    b->used = s;
}
static void lead_art(Bond *b, uint64_t s) {        // the art on the left was changed: what does that mean for the others?
    Cell *t = b->vars[0], *o = b->n > 1 ? b->vars[1] : NULL;
    b->used = s;
    if (holds(b)) return;
    if (b->r.pic == PIXELS) dn_fail("%s is worked out by the bond on line %d (%s), so it can't be painted itself", t->name, b->r.line, b->r.text);
    if (b->r.pic == PLACES && o->fixed != s) {
        Art *a = t->val.a, *r = art_copy(o->val.a);
        for (int64_t y = 0; y < a->h; y++) for (int64_t x = 0; x < a->w; x++) {
            int64_t at[2];
            b->r.pixel(b->vars, x, y, at);
            if (inside(r, at[0], at[1]) && !same_pixel(a->px[y * a->w + x], pixel_at(o->val.a, at[0], at[1]))) r->px[at[1] * r->w + at[0]] = a->px[y * a->w + x];
        }
        put_value(o, (Slot){.a = r});
        worked_out(o, s, (Cause){.how = BY_BOND, .bond = b, .n = 1});
    }
    t->val.a = worked_art(b);     // one pixel there may be several here, and pixels from outside stay empty
}
static void solve_for(Bond *b, int k, uint64_t s) {
    if (b->r.pic) { follow_art(b, s); return; }
    Cell *t = b->vars[k];
    if (!b->r.solve[k]) dn_fail("can't work out %s from the bond on line %d (%s); if it is exact, try declaring it as real", t->name, b->r.line, b->r.text);
    Slot was = t->val, v;
    b->r.solve[k](b->vars);
    v = t->val; t->val = was;
    put_value(t, v);
    if (!holds(b)) dn_fail("no value of %s fits the bond on line %d (%s)", t->name, b->r.line, b->r.text);
    worked_out(t, s, (Cause){.how = BY_BOND, .bond = b, .n = 1});
    b->used = s;
}
static char *lines_of(Bond **e, int k) {
    char *s = "";
    for (int i = 0; i < k; i++) s = dn_concat(dn_concat(s, i ? (i == k - 1 ? " and " : ", ") : ""), dn_num_text((Num){e[i]->r.line, 1}));
    return s;
}
static char *names_of(Cell **x, int k) {
    char *s = "";
    for (int i = 0; i < k; i++) s = dn_concat(dn_concat(s, i ? (i == k - 1 ? " and " : ", ") : ""), x[i]->name);
    return s;
}
static bool all_hold(Bond **e, int k) {
    Trap t;
    if (TRAPPED(t)) return false;
    for (int i = 0; i < k; i++) if (!holds(e[i])) { trap = t.outer; return false; }
    trap = t.outer;
    return true;
}
static bool residuals_exact(Bond **e, Cell **x, const Num *at, int k, Num *r) {
    Trap t;
    if (TRAPPED(t)) return false;
    for (int i = 0; i < k; i++) x[i]->val.n = at[i];
    for (int i = 0; i < k; i++) { Slot o; e[i]->r.resid(e[i]->vars, &o); r[i] = o.n; }
    trap = t.outer;
    return true;
}
static const Num zero_ = {0, 1}, one_ = {1, 1};
// Exact elimination. 1: solved, 0: doesn't decide every variable, -1: not a linear system
static int solve_exact(Bond **e, Cell **x, int k) {
    for (int i = 0; i < k; i++) if (*x[i]->desc != 'n' || e[i]->r.rkind != 'n') return -1;
    int w = k + 1;
    Num *a = NEW(Num, k * w), *p = NEW(Num, k), *r0 = NEW(Num, k), *r = NEW(Num, k), *sum = NEW(Num, k);
    for (int i = 0; i < k; i++) p[i] = zero_;
    if (!residuals_exact(e, x, p, k, r0)) return -1;
    memcpy(sum, r0, sizeof(Num) * (size_t)k);
    for (int j = 0; j < k; j++) {
        p[j] = one_;
        if (!residuals_exact(e, x, p, k, r)) return -1;
        p[j] = zero_;
        for (int i = 0; i < k; i++) {
            a[i * w + j] = dn_num_sub(r[i], r0[i]);
            sum[i] = dn_num_add(sum[i], dn_num_mul(a[i * w + j], (Num){j + 2, 1}));
        }
    }
    for (int j = 0; j < k; j++) p[j] = (Num){j + 2, 1};      // is it really linear?
    if (!residuals_exact(e, x, p, k, r)) return -1;
    for (int i = 0; i < k; i++) if (dn_num_cmp(r[i], sum[i])) return -1;
    for (int i = 0; i < k; i++) a[i * w + k] = dn_num_sub(zero_, r0[i]);
    int row = 0;
    for (int j = 0; j < k; j++) {
        int q = row;
        while (q < k && !dn_num_cmp(a[q * w + j], zero_)) q++;
        if (q == k) continue;
        for (int i = 0; i < w; i++) { Num t = a[q * w + i]; a[q * w + i] = a[row * w + i]; a[row * w + i] = t; }
        for (int i = 0; i < k; i++) {
            if (i == row) continue;
            Num f = dn_num_div(a[i * w + j], a[row * w + j]);
            for (int m = j; m < w; m++) a[i * w + m] = dn_num_sub(a[i * w + m], dn_num_mul(f, a[row * w + m]));
        }
        row++;
    }
    for (int i = row; i < k; i++) if (dn_num_cmp(a[i * w + k], zero_)) dn_fail("the bonds on lines %s contradict each other: no %s fits them all", lines_of(e, k), names_of(x, k));
    if (row < k) return 0;
    for (int i = 0; i < k; i++) x[i]->val.n = dn_num_div(a[i * w + k], a[i * w + i]);
    return 1;
}
static bool residuals_real(Bond **e, Cell **x, const double *at, int k, double *r) {
    Trap t;
    if (TRAPPED(t)) return false;
    for (int i = 0; i < k; i++) if (*x[i]->desc == 'n') x[i]->val.n = dn_num_of_real(at[i]); else x[i]->val.r = at[i];
    bool ok = true;
    for (int i = 0; i < k; i++) {
        Slot o;
        e[i]->r.resid(e[i]->vars, &o);
        r[i] = e[i]->r.rkind == 'n' ? dn_num_real(o.n) : o.r;
        ok &= isfinite(r[i]) != 0;
    }
    trap = t.outer;
    return ok;
}
static double size_of(const double *r, int k) { double s = 0; for (int i = 0; i < k; i++) s += r[i] * r[i]; return s; }
static bool gauss(double *a, double *b, int k) {   // a is k by k; the answer replaces b
    for (int j = 0; j < k; j++) {
        int q = j; double big = 0;
        for (int i = 0; i < k; i++) big = fmax(big, fabs(a[i * k + j]));
        for (int i = j; i < k; i++) if (fabs(a[i * k + j]) > fabs(a[q * k + j])) q = i;
        if (!(fabs(a[q * k + j]) > 1e-9 * fmax(big, 1e-300))) return false;
        for (int m = 0; m < k; m++) { double t = a[q * k + m]; a[q * k + m] = a[j * k + m]; a[j * k + m] = t; }
        double t = b[q]; b[q] = b[j]; b[j] = t;
        for (int i = 0; i < k; i++) {
            if (i == j) continue;
            double f = a[i * k + j] / a[j * k + j];
            for (int m = j; m < k; m++) a[i * k + m] -= f * a[j * k + m];
            b[i] -= f * b[j];
        }
    }
    for (int j = 0; j < k; j++) b[j] /= a[j * k + j];
    return true;
}
static Num nearby_fraction(double x) {   // the simplest fraction this could be a rounding of
    double v = fabs(x), t = v; int64_t n0 = 0, d0 = 1, n = 1, d = 0;
    for (int i = 0; i < 40; i++) {
        double f = floor(t);
        if (f * (double)n + (double)n0 > 1e15 || f * (double)d + (double)d0 > 1e7) break;
        int64_t n1 = (int64_t)f * n + n0, d1 = (int64_t)f * d + d0;
        n0 = n; d0 = d; n = n1; d = d1;
        if (fabs((double)n / (double)d - v) <= 1e-11 * fmax(1, v) || t == f) break;
        t = 1 / (t - f);
    }
    return d ? (Num){x < 0 ? -n : n, d} : dn_num_of_real(x);
}
// Newton's method in several variables. 1: solved, 0: the bonds don't decide every variable
static int solve_newton(Bond **e, Cell **x, int k) {
    static const double starts[] = {0, 1, 0.1, 10, -1, 100, -10, 1000};
    size_t row = sizeof(double) * (size_t)k;
    double *p = dn_alloc(row, false), *r = dn_alloc(row, false), *up = dn_alloc(row, false), *down = dn_alloc(row, false),
           *q = dn_alloc(row, false), *step = dn_alloc(row, false), *jac = dn_alloc(row * (size_t)k, false), *first = dn_alloc(row, false);
    bool known = true, exact = true, regular = false;
    for (int i = 0; i < k; i++) {
        known &= x[i]->known; exact &= *x[i]->desc == 'n';
        first[i] = *x[i]->desc == 'n' ? dn_num_real(x[i]->val.n) : x[i]->val.r;
    }
    for (int st = known ? 0 : 1; st < 8; st++) {
        for (int i = 0; i < k; i++) p[i] = st ? starts[st] * (1 + 0.37 * i) : first[i];
        if (!residuals_real(e, x, p, k, r)) continue;
        for (int it = 0; it < 100; it++) {
            double err = size_of(r, k);
            if (err == 0) break;
            bool ok = true;
            for (int j = 0; j < k && ok; j++) {
                double at = p[j], h = 1e-6 * fmax(1, fabs(at));
                p[j] = at + h; ok = residuals_real(e, x, p, k, up);
                p[j] = at - h; ok = ok && residuals_real(e, x, p, k, down);
                p[j] = at;
                for (int i = 0; i < k; i++) jac[i * k + j] = (up[i] - down[i]) / (2 * h);
            }
            if (!ok) break;
            memcpy(step, r, row);
            if (!gauss(jac, step, k)) break;
            regular = true;
            double t = 1, big = 0;
            for (int tries = 0; ; tries++, t /= 2) {     // shorter steps until it gets closer
                for (int i = 0; i < k; i++) q[i] = p[i] - t * step[i];
                if (residuals_real(e, x, q, k, up) && (size_of(up, k) < err || tries == 25)) break;
                if (tries == 25) { ok = false; break; }
            }
            if (!ok) break;
            for (int i = 0; i < k; i++) big = fmax(big, fabs(q[i] - p[i]) / fmax(1, fabs(q[i])));
            memcpy(p, q, row); memcpy(r, up, row);
            if (big <= 1e-15) break;
        }
        for (int i = 0; i < k; i++) if (*x[i]->desc == 'n') x[i]->val.n = nearby_fraction(p[i]); else x[i]->val.r = p[i];
        if (all_hold(e, k)) return 1;
    }
    if (!regular) return 0;
    dn_fail("couldn't find values of %s that fit the bonds on lines %s%s", names_of(x, k), lines_of(e, k), exact ? "; if they aren't exact numbers, declare them as real" : "");
}

// Finds bonds that decide their variables only when taken together. Which bonds can fix which variables is a
// matching problem; variables reachable from an unmatched one are still open (Dulmage-Mendelsohn).
typedef struct { Bond **e; Cell **x; int ne, nx; int *of_bond, *of_var; bool *mark; } Block;
static bool augment(Block *k, int b) {
    for (int i = 0; i < k->e[b]->n; i++) {
        int v = k->e[b]->vars[i]->slot;
        if (v < 0 || k->mark[v]) continue;
        k->mark[v] = true;
        if (k->of_var[v] < 0 || augment(k, k->of_var[v])) { k->of_var[v] = b; k->of_bond[b] = v; return true; }
    }
    return false;
}
static void mark_open(Block *k, int v) {
    if (k->mark[v]) return;
    k->mark[v] = true;
    for (int b = 0; b < k->ne; b++) for (int i = 0; i < k->e[b]->n; i++) if (k->e[b]->vars[i]->slot == v && k->of_bond[b] >= 0) mark_open(k, k->of_bond[b]);
}
enum { UNKNOWN, MOVABLE, DERIVED };   // which variables may be solved for
static bool may_solve(const Cell *c, int mode, uint64_t s) {
    if (c->constant) return false;
    if (!c->known) return true;
    return mode != UNKNOWN && c->fixed != s && !(mode == DERIVED && c->given);
}
static bool solve_block(Group g, uint64_t s, int mode, Bond *must) {
    Block k = {.e = NEW(Bond *, g.nb), .x = NEW(Cell *, g.n)};
    bool *in = dn_alloc((size_t)g.nb + 1, false);
    for (int i = 0; i < g.n; i++) g.c[i]->slot = -1;
    for (int b = 0; b < g.nb; b++) for (int i = 0; i < g.b[b]->n; i++) if (g.b[b]->vars[i]->constant) g.b[b]->vars[i]->slot = -1;
    for (bool more = true; more;) {      // `must` and everything it touches, or all bonds
        more = false;
        for (int b = 0; b < g.nb; b++) {
            Bond *q = g.b[b];
            if (in[b] || q->r.kind != EQUAL || q->used == s || !q->r.resid) continue;
            bool join = !must || q == must, fits = false;
            for (int i = 0; i < q->n; i++) {
                Cell *v = q->vars[i];
                if (v->slot >= 0) join = true;
                if (may_solve(v, mode, s)) { fits = true; if (*v->desc != 'n' && *v->desc != 'r') { fits = false; break; } }
            }
            if (!join || !fits) continue;
            in[b] = more = true;
            k.e[k.ne++] = q;
            for (int i = 0; i < q->n; i++) { Cell *v = q->vars[i]; if (v->slot < 0 && may_solve(v, mode, s)) { v->slot = k.nx; k.x[k.nx++] = v; } }
        }
    }
    if (!k.ne) return false;
    k.of_bond = NEW(int, k.ne); k.of_var = NEW(int, k.nx); k.mark = NEW(bool, k.nx);
    for (int i = 0; i < k.nx; i++) k.of_var[i] = -1;
    for (int b = 0; b < k.ne; b++) { k.of_bond[b] = -1; memset(k.mark, 0, (size_t)k.nx); augment(&k, b); }
    memset(k.mark, 0, (size_t)k.nx);
    for (int i = 0; i < k.nx; i++) if (k.of_var[i] < 0) mark_open(&k, i);
    if (must) for (int i = 0; i < must->n; i++) if (must->vars[i]->slot >= 0 && k.mark[must->vars[i]->slot]) return false;
    Bond **e = NEW(Bond *, k.ne); Cell **x = NEW(Cell *, k.ne);
    int n = 0; bool has = !must;
    for (int b = 0; b < k.ne; b++) if (k.of_bond[b] >= 0 && !k.mark[k.of_bond[b]]) { e[n] = k.e[b]; x[n++] = k.x[k.of_bond[b]]; has |= k.e[b] == must; }
    if (!n || (must && !has)) return false;
    if (n == 1) { for (int i = 0; i < e[0]->n; i++) if (e[0]->vars[i] == x[0]) { solve_for(e[0], i, s); return true; } }
    State *old = NEW(State, n);
    for (int i = 0; i < n; i++) old[i] = state_of(x[i]);
    int r = solve_exact(e, x, n);
    if (r < 0) { for (int i = 0; i < n; i++) set_state(x[i], &old[i]); r = solve_newton(e, x, n); }
    if (!r) { for (int i = 0; i < n; i++) set_state(x[i], &old[i]); return false; }
    for (int i = 0; i < n; i++) { e[i]->used = s; worked_out(x[i], s, (Cause){.how = BY_BOND, .bond = e[i], .all = e, .n = n}); }
    return true;
}

// ---------- settling: push changes through the group until every equation holds again ----------
static bool leads(const Bond *b, uint64_t s) { return b->r.kind == EQUAL && b->used != s && b->r.lhs >= 0 && b->vars[b->r.lhs]->fixed != s; }
// Of the bonds that would update the variable on their left, take one whose right side is final.
static Bond *next_lead(Group g, Bond **l, int n, uint64_t s) {
    for (int strict = 1; strict >= 0; strict--)
        for (int i = 0; i < n; i++) {
            bool ready = true;
            for (int k = 0; k < l[i]->n && ready; k++) {
                Cell *v = l[i]->vars[k];
                if (k == l[i]->r.lhs || v->constant || v->fixed == s) continue;
                for (int j = 0; j < (strict ? g.nb : n) && ready; j++) {
                    Bond *o = strict ? g.b[j] : l[j];
                    if (o != l[i] && leads(o, s) && o->vars[o->r.lhs] == v) ready = false;
                }
            }
            if (ready) return l[i];
        }
    return l[0];
}
static void settle(Group g, uint64_t s) {
    size_t mark = pool_used;
    Bond **lead = TEMP(Bond *, g.nb);
    for (;;) {
        bool progress = false, pair = false;
        Bond *stuck = NULL; int nl = 0;
        for (int i = 0; i < g.nb; i++) {
            Bond *b = g.b[i];
            if (b->r.kind != EQUAL || b->used == s) continue;
            int unknown = 0, uk = -1, free = 0, fk = -1; bool touched = b->fresh == s;
            for (int k = 0; k < b->n; k++) {
                Cell *v = b->vars[k];
                if (v->constant) continue;
                touched |= v->changed == s;
                if (!v->known) { unknown++; uk = k; }
                else if (v->fixed != s) { free++; fk = k; }
            }
            if (!touched || (b->r.pic && g.draft)) continue;
            if (b->r.pic) {
                bool known = b->vars[0]->known;
                if (!known) dn_fail("%s needs a size before the bond on line %d, for example: var %s = art(16, 16)", b->vars[0]->name, b->r.line, b->vars[0]->name);
                if (unknown && b->r.pic != INKS) continue;       // it waits; a color without a value just isn't seen
                if (b->vars[0]->fixed != s) { lead[nl++] = b; continue; }
                lead_art(b, s);
                progress = true;
                continue;
            }
            if (unknown > 1) { pair = true; continue; }
            if (unknown == 1) solve_for(b, uk, s);
            else if (!free) { if (!holds(b)) dn_fail("this contradicts the bond on line %d (%s)", b->r.line, b->r.text); b->used = s; }
            else if (free == 1) solve_for(b, fk, s);
            else if (leads(b, s)) { lead[nl++] = b; continue; }
            else { stuck = b; continue; }
            progress = true;
        }
        if (progress) continue;
        if (nl) { Bond *b = next_lead(g, lead, nl, s); solve_for(b, b->r.lhs, s); continue; }
        if (pair && solve_block(g, s, UNKNOWN, NULL)) continue;
        if (!stuck) break;
        // Several variables could change: first ask if the bonds leave only one answer, then keep what the program set itself.
        if (holds(stuck)) { stuck->used = s; continue; }
        if (solve_block(g, s, MOVABLE, stuck) || solve_block(g, s, DERIVED, stuck)) continue;
        const char *a = NULL;
        for (int k = 0; k < stuck->n && !a; k++) if (!stuck->vars[k]->constant && stuck->vars[k]->fixed != s) a = stuck->vars[k]->name;
        dn_fail("more than one variable could change to satisfy the bond on line %d (%s).\n  Say what stays the same, for example: ... keeping %s", stuck->r.line, stuck->r.text, a);
    }
    for (int i = 0; i < g.nb; i++) {     // a variable may have changed again after its bond was used
        Bond *b = g.b[i]; bool ready = b->r.kind == EQUAL && b->used == s;
        for (int k = 0; k < b->n && ready; k++) ready = b->vars[k]->known;
        if (ready && !holds(b)) dn_fail("this contradicts the bond on line %d (%s)", b->r.line, b->r.text);
    }
    pool_used = mark;
}
static Bond *broken_limit(Group g, uint64_t s) {
    for (int i = 0; i < g.nb; i++) {
        Bond *b = g.b[i];
        if (b->r.kind != LIMIT) continue;
        bool known = true, touched = b->fresh == s;
        for (int k = 0; k < b->n; k++) { known &= b->vars[k]->known; touched |= b->vars[k]->changed == s; }
        if (known && touched && !holds(b)) return b;
    }
    return NULL;
}
// A change to some cells: `hold` marks cells (by place in the group) that must stay the same.
typedef struct { Cell **c; Slot *v; Cause *why; int n; bool given; const bool *hold; Bond *fresh; } Change;
static uint64_t change(Group g, const Change *in) {
    State *old = temp_states(g);
    bool *hold = TEMP(bool, g.n);
    if (in->hold) memcpy(hold, in->hold, (size_t)g.n);
    int n = in->n;
    Cell **c = TEMP(Cell *, n), *origin = NULL;
    Slot *v = TEMP(Slot, n); Cause *why = TEMP(Cause, n), origin_why = {0};
    if (n) { memcpy(c, in->c, 8 * (size_t)n); memcpy(v, in->v, sizeof(Slot) * (size_t)n); memcpy(why, in->why, sizeof(Cause) * (size_t)n); }
    for (int round = 0;; round++) {
        uint64_t s = ++stamp;
        for (int i = 0; i < g.n; i++) if (hold[i]) g.c[i]->fixed = s;
        if (in->fresh) in->fresh->fresh = s;
        for (int i = 0; i < n; i++) {
            put_value(c[i], v[i]);
            c[i]->known = true; c[i]->given = in->given;
            c[i]->fixed = c[i]->changed = s; c[i]->moved = tx; c[i]->why = why[i];
        }
        settle(g, s);
        Bond *b = broken_limit(g, s);
        if (!b) {
            if (origin) { origin->why = origin_why; origin->given = in->given; }
            return s;
        }
        // Too far. Work out how far this limit allows, and start again from there.
        int k = -1, j = -1, moved = 0;
        for (int i = 0; i < b->n; i++) {
            if (b->vars[i]->constant || b->vars[i]->changed != s) continue;
            moved++;
            if (j < 0) k = i;
            for (int q = 0; q < n && j < 0; q++) if (c[q] == b->vars[i]) { j = q; k = i; }
        }
        if (round == 60 || k < 0 || (j < 0 && (moved != 1 || n != 1)) || !b->r.solve[k]) dn_fail("this breaks the limit on line %d (%s)", b->r.line, b->r.text);
        Cell *t = b->vars[k];
        Cause through = t->why;
        b->r.solve[k](b->vars);
        if (!holds(b)) dn_fail("no value of %s fits the limit on line %d (%s)", t->name, b->r.line, b->r.text);
        if (j >= 0) {
            if (!why[j].limit) why[j].asked = v[j];
            why[j].limit = b;
        } else {   // the limit is further along the chain: put t on the limit and let the first variable follow it
            if (!origin) { origin = c[0]; origin_why = why[0]; origin_why.asked = v[0]; }
            origin_why.limit = b;
            for (int i = 0; i < g.n; i++) if (g.c[i]->known && g.c[i]->changed != s) hold[i] = true;
            j = 0; c[0] = t; why[0] = through;
        }
        v[j] = t->val;
        restore(g, old);
    }
}
// Try to make a wish come true without disturbing what is already decided.
static bool grant(Group g, Bond *b, const bool *hold, uint64_t *s) {
    State *old = temp_states(g);
    Cell *t = b->vars[b->r.lhs];
    const size_t mark = pool_used;
    Trap tr;
    if (TRAPPED(tr)) {
        pool_used = mark;
        restore(g, old);
        *s = ++stamp;
        for (int i = 0; i < g.n; i++) if (hold[i]) g.c[i]->fixed = *s;
        return false;
    }
    if (!b->r.solve[b->r.lhs]) dn_fail("can't work it out");
    Slot was = t->val, v;
    b->r.solve[b->r.lhs](b->vars);
    v = t->val; t->val = was;
    Cause why = {.how = BY_WISH, .bond = b, .n = 1};
    *s = change(g, &(Change){.c = &t, .v = &v, .why = &why, .n = 1, .hold = hold});
    trap = tr.outer;
    return true;
}
static void move(Group g, const Change *in) {
    size_t mark = pool_used;
    uint64_t s = change(g, in);
    int nw = 0;
    Bond **w = TEMP(Bond *, g.nb);
    for (int i = 0; i < g.nb; i++) if (g.b[i]->r.kind == WISH) {   // earlier wishes matter more
        int j = nw++;
        for (; j && w[j - 1]->id > g.b[i]->id; j--) w[j] = w[j - 1];
        w[j] = g.b[i];
    }
    for (int i = 0; i < nw; i++) {
        Bond *b = w[i]; Cell *t = b->vars[b->r.lhs];
        bool ready = true;
        for (int k = 0; k < b->n; k++) ready &= b->vars[k]->known || b->vars[k] == t;
        if (!ready) continue;
        if (!t->known || (t->fixed != s && !holds(b))) {
            bool *hold = TEMP(bool, g.n);
            for (int k = 0; k < g.n; k++) hold[k] = g.c[k]->fixed == s;
            grant(g, b, hold, &s);
        }
        if (t->known && holds(b)) for (int k = 0; k < b->n; k++) b->vars[k]->fixed = s;
    }
    pool_used = mark;
}

// ---------- memory ----------
static void push_past(Cell *c, const State *own, Snapshot *snap) {
    if (c->npast < c->shared || (c->shared && c->limit && c->npast >= 2 * c->limit)) {   // don't overwrite those entries
        Past *p = NEW(Past, c->cappast);
        if (c->npast) memcpy(p, c->past, (size_t)c->npast * sizeof(Past));
        c->past = p; c->shared = 0;
    }
    if (c->limit && c->npast >= 2 * c->limit) {   // drop the oldest half
        memmove(c->past, c->past + (c->npast - c->limit), (size_t)c->limit * sizeof(Past));
        c->npast = c->limit;
        memset(c->past + c->npast, 0, (size_t)(c->cappast - c->npast) * sizeof(Past));
    }
    if (c->npast == c->cappast) {
        c->cappast = c->cappast ? c->cappast * 2 : 8;
        Past *p = NEW(Past, c->cappast);
        if (c->npast) memcpy(p, c->past, (size_t)c->npast * sizeof(Past));
        c->past = p;
    }
    c->past[c->npast++] = (Past){*own, snap, tx};
}
static void remember(Group g, State *old) {   // after a change: every remembered cell that moved keeps its old value
    Snapshot *snap = NULL;
    for (int i = 0; i < g.n; i++) {
        if (!g.c[i]->remember || g.c[i]->moved != tx || !old[i].known) continue;
        if (!snap) { snap = NEW(Snapshot, 1); *snap = (Snapshot){g.c, old, g.n}; }
        push_past(g.c[i], &old[i], snap);
    }
}
void dn_cell_set(Cell *c, const Slot *v, Cell **keep, int nkeep) {
    tx++;
    Cause why = {.how = BY_SET, .line = dn_line};
    if (!c->nbonds) {
        if (c->remember && c->known) { State old = state_of(c); push_past(c, &old, NULL); }
        put_value(c, *v);
        c->known = c->given = true; c->moved = tx; c->why = why;
        return;
    }
    Group g = group_of(c);
    State *old = save_states(g);
    bool *hold = dn_alloc((size_t)g.n + 1, false);
    for (int i = 0; i < g.n; i++) for (int k = 0; k < nkeep; k++) if (g.c[i] == keep[k]) hold[i] = true;
    Slot val = *v;
    move(g, &(Change){.c = &c, .v = &val, .why = &why, .n = 1, .given = true, .hold = hold});
    remember(g, old);
}
static int64_t avail(const Cell *c) { return c->limit && c->npast > c->limit ? c->limit : c->npast; }
static void rewind_one(Cell *c, int64_t steps) {
    Past p = c->past[c->npast - steps];
    c->npast -= steps;
    set_state(c, &p.own);
    if (!c->nbonds) return;
    Group g = group_of(c);
    uint64_t s = ++stamp;
    c->fixed = c->changed = s;
    if (p.snap) for (int i = 0; i < p.snap->n; i++) {
        Cell *k = p.snap->cells[i];
        set_state(k, &p.snap->old[i]);
        k->fixed = k->changed = s;
    }
    for (int i = 0; i < g.n; i++) while (g.c[i]->npast && g.c[i]->past[g.c[i]->npast - 1].tx >= p.tx) g.c[i]->npast--;
    settle(g, s);
}
// Several variables go back to where each was `steps` changes ago; bonded ones may already have followed another.
void dn_rewind(Cell **c, int n, int64_t steps) {
    if (steps < 0) dn_fail("rewind can't go forward");
    uint64_t *to = NEW(uint64_t, n);
    for (int i = 0; i < n; i++) {
        int64_t k = steps < avail(c[i]) ? steps : avail(c[i]);
        to[i] = k ? c[i]->past[c[i]->npast - k].tx : UINT64_MAX;
    }
    for (int i = 0; i < n; i++) {
        int64_t k = 0;
        while (k < c[i]->npast && c[i]->past[c[i]->npast - 1 - k].tx >= to[i]) k++;
        if (k) rewind_one(c[i], k);
    }
}
Slot *dn_before(Cell *c, int64_t n) {
    if (n == 0 && c->known) return &c->val;
    if (n < 0 || n > avail(c)) dn_fail("%s doesn't remember that far back (it has %ld earlier values)", c->name, avail(c));
    return &c->past[c->npast - n].own.val;
}
int64_t dn_changes(Cell *c) { return avail(c); }
List *dn_history(Cell *c, const char *desc) {
    int64_t n = avail(c), es = (int64_t)stride(*desc);
    List *l = dn_list(n + c->known, desc);
    for (int64_t i = 0; i < n; i++) memcpy(l->data + i * es, &c->past[c->npast - n + i].own.val, (size_t)es);
    if (c->known) memcpy(l->data + n * es, &c->val, (size_t)es);
    return l;
}

// ---------- creating bonds ----------
static void enforce(Group g, Bond *b) {   // a new bond: make it true, or fail
    int unknown = 0, uk = -1, vars = 0, only = -1;
    for (int i = 0; i < b->n; i++) {
        Cell *c = b->vars[i];
        if (c->constant) continue;
        vars++; only = i;
        if (!c->known) { unknown++; uk = i; }
    }
    if (b->r.kind == RATE || !vars) return;
    bool *hold = dn_alloc((size_t)g.n + 1, false);
    Change ch = {.hold = hold, .fresh = b};
    int k = -1;
    if (b->r.kind == EQUAL) {
        if (!unknown && holds(b)) return;
        k = unknown == 1 ? uk : unknown ? -1 : b->r.lhs;
        if (!unknown && k < 0) dn_fail("the current values don't satisfy this bond (%s)", b->r.text);
    } else if (b->r.kind == LIMIT) {
        if (unknown || holds(b)) return;
        k = vars == 1 ? only : b->r.lhs;
        if (k < 0 || !b->r.solve[k]) dn_fail("the current values are outside this limit (%s)", b->r.text);
        Cell *t = b->vars[k];
        Slot was = t->val, v;
        b->r.solve[k](b->vars);
        v = t->val; t->val = was;
        Cause why = {.how = BY_LIMIT, .bond = b, .n = 1};
        ch.c = &t; ch.v = &v; ch.why = &why; ch.n = 1;
        move(g, &ch);
        return;
    }
    if (b->r.kind == EQUAL) for (int i = 0; i < g.n; i++) for (int j = 0; j < b->n; j++) if (b->vars[j] == g.c[i] && j != k && g.c[i]->known) hold[i] = true;
    move(g, &ch);
}
static void add_bond(Cell **vars, int n, Rule r) {
    Bond *b = NEW(Bond, 1);
    b->vars = NEW(Cell *, n);
    Cell *some = NULL;
    for (int i = 0; i < n; i++) {
        Cell *c = b->vars[i] = vars[i];
        if (c->constant) {   // copy constants: the bond outlives the statement
            b->vars[i] = NEW(Cell, 1);
            *b->vars[i] = *c;
            continue;
        }
        some = c;
        if (c->nbonds == c->capbonds) {
            c->capbonds = c->capbonds ? c->capbonds * 2 : 4;
            Bond **t = NEW(Bond *, c->capbonds);
            if (c->nbonds) memcpy(t, c->bonds, 8 * (size_t)c->nbonds);
            c->bonds = t;
        }
        c->bonds[c->nbonds++] = b;
    }
    b->r = r;
    b->n = n; b->id = ++bond_id;
    if (!some) return;
    tx++;
    Group g = group_of(some);
    State *old = save_states(g);
    enforce(g, b);
    remember(g, old);
}
void dn_bond(Cell **vars, int n, void (**solve)(Cell **), bool (*check)(Cell **), void (*resid)(Cell **, Slot *), int kind, int rkind, int lhs, int line, const char *text) {
    add_bond(vars, n, (Rule){solve, check, resid, kind, (char)rkind, lhs, line, text, 0, NULL});
}
void dn_picture(Cell **vars, int n, int pic, void (*pixel)(Cell **, int64_t, int64_t, void *), int line, const char *text) {
    vars[0]->nmirrors += pic == MIRROR;
    add_bond(vars, n, (Rule){.kind = EQUAL, .line = line, .text = text, .pic = pic, .pixel = pixel});
}
// Painting with a variable that the art is bonded to keeps the link: its ink.
uint32_t dn_ink(const Cell *art, const Cell *color) {
    for (int i = 0; i < art->nbonds; i++) if (art->bonds[i]->r.pic == INKS && art->bonds[i]->vars[0] == art)
        for (int k = 1; k < art->bonds[i]->n; k++) if (art->bonds[i]->vars[k] == color) return ink_of(color->name);
    return 0;
}

// ---------- bonds inside structs ----------
// Slot 0 of a bonded struct also tells which fields have no value yet (bit i + 1 of d) and which were given (bit i + 32).
static bool field_unknown(const Slot *s, int i) { return (s[0].n.d >> (i + 1)) & 1; }
void dn_field_check(const Slot *s, int i, const char *name) { if (field_unknown(s, i)) dn_unknown(name); }
void dn_type_bond(int type, const int *fields, int n, void (**solve)(Cell **), bool (*check)(Cell **), void (*resid)(Cell **, Slot *), int kind, int rkind, int lhs, int line, const char *text) {
    Variant *v = &types[type].v[0];
    v->rules = realloc(v->rules, sizeof(FieldRule) * (size_t)(v->nrules + 1));
    Rule *r = malloc(sizeof *r);
    *r = (Rule){solve, check, resid, kind, (char)rkind, lhs, line, text, 0, NULL};
    v->rules[v->nrules++] = (FieldRule){r, fields, n};
    if (kind != LIMIT) for (int i = 0; i < n; i++) v->bonded |= 1l << (fields[i] + 1);   // without a value until worked out
}
// Fields become cells for the length of one change.
static Group open_struct(const Slot *s, const Variant *v) {
    Group g = {.c = TEMP(Cell *, v->n), .n = v->n, .b = TEMP(Bond *, v->nrules), .nb = v->nrules};
    Cell *c = TEMP(Cell, v->n); Bond *b = TEMP(Bond, v->nrules);
    for (int i = 0; i < v->n; i++) {
        g.c[i] = &c[i];
        cell_setup(&c[i], v->fields[i], v->descs[i]);
        c[i].val = s[i + 1];
        c[i].known = !field_unknown(s, i);
        c[i].given = (s[0].n.d >> (i + 32)) & 1;
    }
    for (int i = 0; i < v->nrules; i++) {
        FieldRule *r = &v->rules[i];
        g.b[i] = &b[i];
        b[i].r = *(Rule *)r->rule; b[i].n = r->n; b[i].id = (uint64_t)i;
        b[i].vars = TEMP(Cell *, r->n);
        for (int k = 0; k < r->n; k++) b[i].vars[k] = &c[r->fields[k]];
    }
    return g;
}
static void close_struct(Slot *s, Group g) {
    int64_t d = 1;
    for (int i = 0; i < g.n; i++) { s[i + 1] = g.c[i]->val; if (!g.c[i]->known) d |= 1l << (i + 1); if (g.c[i]->given) d |= 1l << (i + 32); }
    s[0].n.d = d;
}
void dn_struct_made(Slot *s, const char *desc, int64_t given) {   // given: bit i for field i
    Variant *v = &types[atoi(desc + 1)].v[0];
    s[0].n.d = 1 | (v->bonded & ~(given << 1));
    size_t mark = pool_used;
    Group g = open_struct(s, v);
    Cell **c = TEMP(Cell *, g.n); Slot *x = TEMP(Slot, g.n); Cause *why = TEMP(Cause, g.n);
    int n = 0;
    for (int i = 0; i < g.n; i++) if (!field_unknown(s, i)) { c[n] = g.c[i]; x[n++] = s[i + 1]; }
    tx++;
    move(g, &(Change){.c = c, .v = x, .why = why, .n = n, .given = true});
    close_struct(s, g);
    pool_used = mark;
}
void dn_struct_set(Slot *s, const char *desc, int field, int64_t keep) {   // the new value is already in place
    Variant *v = &types[atoi(desc + 1)].v[0];
    size_t mark = pool_used;
    Group g = open_struct(s, v);
    bool *hold = TEMP(bool, g.n);
    for (int i = 0; i < g.n; i++) hold[i] = keep >> i & 1;
    Cause why = {0};
    Slot x = s[field + 1];
    tx++;
    move(g, &(Change){.c = &g.c[field], .v = &x, .why = &why, .n = 1, .given = true, .hold = hold});
    close_struct(s, g);
    pool_used = mark;
}

// ---------- time: bond x' == speed ----------
typedef struct { Group g; Cell **c; Bond **rate; State *base; Cause *why; int n, dim; double dt; bool drafts; } Flow;
static int dim_of(const Cell *c) { return *c->desc == 'r' ? 1 : 2; }
static void flow_to(Flow *f, const double *y, bool draft) {   // every moving variable at once, then whatever depends on them
    size_t mark = pool_used;
    Slot *v = TEMP(Slot, f->n);
    for (int i = 0; i < f->n; i++) { v[i].v.x = *y++; if (dim_of(f->c[i]) == 2) v[i].v.y = *y++; }
    restore(f->g, f->base);
    Group g = f->g;
    g.draft = draft && f->drafts;
    move(g, &(Change){.c = f->c, .v = v, .why = f->why, .n = f->n, .given = true});
    pool_used = mark;
}
static void flow_read(Flow *f, double *y) { for (int i = 0; i < f->n; i++) { *y++ = f->c[i]->val.v.x; if (dim_of(f->c[i]) == 2) *y++ = f->c[i]->val.v.y; } }
static void flow_speed(Flow *f, double *d) {
    for (int i = 0; i < f->n; i++) {
        Bond *b = f->rate[i];
        for (int k = 0; k < b->n; k++) if (!b->vars[k]->known) dn_unknown(b->vars[k]->name);
        Slot o = {0};
        b->r.resid(b->vars, &o);
        *d++ = o.v.x; if (dim_of(f->c[i]) == 2) *d++ = o.v.y;
    }
}
static void runge_kutta(Flow *f, const double *y, double h, double *out) {
    int m = f->dim;
    double k[4][m], p[m];
    static const double at[] = {0, 0.5, 0.5, 1};
    for (int s = 0; s < 4; s++) {
        for (int i = 0; i < m; i++) p[i] = y[i] + (s ? at[s] * h * k[s - 1][i] : 0);
        flow_to(f, p, true);
        flow_speed(f, k[s]);
    }
    for (int i = 0; i < m; i++) out[i] = y[i] + h / 6 * (k[0][i] + 2 * k[1][i] + 2 * k[2][i] + k[3][i]);
}
static void flow_group(Flow *f) {
    State *start = save_states(f->g);    // kept by memory
    size_t mark = pool_used;
    f->base = temp_states(f->g);
    f->dim = 0; f->drafts = true;
    for (int i = 0; i < f->g.nb; i++) if (!f->g.b[i]->r.pic) for (int k = 0; k < f->g.b[i]->n; k++) f->drafts &= *f->g.b[i]->vars[k]->desc != 'a';
    for (int i = 0; i < f->n; i++) f->dim += dim_of(f->c[i]);
    int m = f->dim;
    double y[m], one[m], half[m], two[m], done = 0, h = f->dt, least = fabs(f->dt) / 65536;
    tx++;
    flow_read(f, y);
    while (fabs(done) < fabs(f->dt)) {     // one step against two half steps tells how exact they are
        if (fabs(h) > fabs(f->dt - done)) h = f->dt - done;
        runge_kutta(f, y, h, one);
        runge_kutta(f, y, h / 2, half);
        runge_kutta(f, half, h / 2, two);
        double err = 0;
        for (int i = 0; i < m; i++) { double e = fabs(one[i] - two[i]) / (1e-9 * fmax(1, fabs(two[i]))); err = isfinite(e) ? fmax(err, e) : INFINITY; }
        if (err > 1 && fabs(h) > least) { h /= 2; continue; }
        if (err == INFINITY) dn_fail("time can't flow further: %s grows without end", names_of(f->c, f->n));
        for (int i = 0; i < m; i++) two[i] += (two[i] - one[i]) / 15;     // cancels the largest part of the error
        double left = f->dt - done;
        done = h == left ? f->dt : done + h;
        flow_to(f, two, false);
        for (int i = 0; i < f->g.n; i++) f->base[i] = state_of(f->g.c[i]);
        flow_read(f, y);
        if (err < 0.01) h *= 2;
    }
    pool_used = mark;
    remember(f->g, start);
}
void dn_flow(Cell **c, int n, double dt) {
    if (!isfinite(dt)) dn_fail("time can't flow by %g", dt);
    if (dt == 0) return;
    bool *done = dn_alloc((size_t)n + 1, false);
    for (int i = 0; i < n; i++) {
        if (done[i]) continue;
        Flow f = {.g = group_of(c[i]), .c = NEW(Cell *, n), .rate = NEW(Bond *, n), .why = NEW(Cause, n), .dt = dt};
        uint64_t s = stamp;
        for (int j = i; j < n; j++) {
            if (c[j]->seen != s) continue;
            done[j] = true;
            Bond *r = NULL;
            for (int k = 0; k < c[j]->nbonds; k++) if (c[j]->bonds[k]->r.kind == RATE && c[j]->bonds[k]->vars[c[j]->bonds[k]->r.lhs] == c[j]) r = c[j]->bonds[k];
            if (!r) continue;    // its bond hasn't been reached yet
            if (!c[j]->known) dn_unknown(c[j]->name);
            f.why[f.n] = (Cause){.how = BY_FLOW, .line = dn_line, .bond = r, .n = 1};
            f.rate[f.n] = r; f.c[f.n++] = c[j];
        }
        if (f.n) flow_group(&f);
    }
}

// ---------- why ----------
static char *shown(const Cell *c, const Slot *v) {
    if (*c->desc != 'a') return dn_text_of(v, c->desc);
    return dn_concat(dn_concat("art of ", dn_num_text((Num){v->a->w, 1})), dn_concat(" by ", dn_concat(dn_num_text((Num){v->a->h, 1}), " pixels")));
}
static void explain(Cell *c, int depth, uint64_t s) {
    printf("%*s%s ", depth * 2, "", c->name);
    c->seen = s;
    if (!c->known) {
        printf("has no value yet");
        bool any = false;
        for (int i = 0; i < c->nbonds; i++) if (c->bonds[i]->r.kind == EQUAL) { printf("%s %s (line %d)", any ? "," : "; it waits for", c->bonds[i]->r.text, c->bonds[i]->r.line); any = true; }
        putchar('\n');
        return;
    }
    printf("= %s", shown(c, &c->val));
    if (c->constant) { puts(", which never changes"); return; }
    Cause *w = &c->why;
    switch (w->how) {
        case BY_SET:
            if (w->limit) printf(", asked to be %s on line %d", shown(c, &w->asked), w->line);
            else printf(", set on line %d", w->line);
            break;
        case BY_BOND:
            if (!w->all) { printf(", from %s (line %d)", w->bond->r.text, w->bond->r.line); break; }
            printf(", solved from ");
            for (int i = 0; i < w->n; i++) printf("%s%s (line %d)", i ? (i == w->n - 1 ? " and " : ", ") : "", w->all[i]->r.text, w->all[i]->r.line);
            break;
        case BY_FLOW: printf(", moved by %s (line %d) as time flowed on line %d", w->bond->r.text, w->bond->r.line, w->line); break;
        case BY_WISH: printf(", from the wish %s (line %d)", w->bond->r.text, w->bond->r.line); break;
        case BY_LIMIT: printf(", moved inside the limit %s (line %d)", w->bond->r.text, w->bond->r.line); break;
        default: break;
    }
    if (w->limit) printf(", but stopped by the limit %s (line %d)", w->limit->r.text, w->limit->r.line);
    putchar('\n');
    if (w->how == BY_SET || w->how == BY_LIMIT || !w->bond) return;
    for (int i = 0; i < w->n; i++) {
        Bond *b = w->all ? w->all[i] : w->bond;
        for (int k = 0; k < b->n; k++) {
            Cell *v = b->vars[k];
            bool together = w->all && v->why.all == w->all;    // solved at the same time: it has the same explanation
            if (v->seen != s && !together) explain(v, depth + 1, s);
        }
    }
}
void dn_why(Cell *c) {
    explain(c, 0, ++stamp);
    if (!avail(c)) return;
    State *p = &c->past[c->npast - 1].own;
    printf("  before that it was %s", shown(c, &p->val));
    if (p->why.how == BY_SET) printf(", set on line %d", p->why.line);
    else if (p->why.bond) printf(", from %s (line %d)", p->why.bond->r.text, p->why.bond->r.line);
    putchar('\n');
}

// ---------- imagine: try a future, then come back ----------
typedef struct { void *addr; Cell *cell; const char *desc; Slot val; } Kept;
typedef struct { Trap t; bool keep, catches; int n; size_t pool; Kept k[]; } Future;   // the trap comes first: codegen calls setjmp on it
_Static_assert(offsetof(Trap, j) == 0, "codegen calls setjmp on a Future");
Future *dn_imagine(int n, bool catches) {
    Future *f = dn_alloc(sizeof(Future) + sizeof(Kept) * (size_t)n, true);
    f->catches = catches; f->pool = pool_used;
    return f;
}
static size_t width(char k) { return k == 'b' ? 1 : stride(k); }
void dn_imagine_var(Future *f, void *addr, const char *desc) {
    Kept *k = &f->k[f->n++];
    *k = (Kept){.addr = addr, .desc = desc};
    memcpy(&k->val, addr, width(*desc));
    if (is_ref(*desc) && k->val.l) k->val.l = dn_copy(k->val.l, desc);
}
void dn_imagine_cell(Future *f, Cell *c) {
    Kept *k = &f->k[f->n++];
    *k = (Kept){.addr = c, .cell = NEW(Cell, 1)};
    if (c->npast > c->shared) c->shared = c->npast;
    *k->cell = *c;
}
void dn_imagine_go(Future *f) { if (f->catches) { f->t.outer = trap; trap = &f->t; } }
void dn_imagine_undo(Future *f) {
    pool_used = f->pool;
    for (int i = 0; i < f->n; i++) {
        if (f->k[i].cell) *(Cell *)f->k[i].addr = *f->k[i].cell;
        else memcpy(f->k[i].addr, &f->k[i].val, width(*f->k[i].desc));
    }
}
void dn_imagine_end(Future *f) {
    if (f->catches) trap = f->t.outer;
    if (!f->keep) dn_imagine_undo(f);
}
void dn_keep(Future *f) { f->keep = true; }
