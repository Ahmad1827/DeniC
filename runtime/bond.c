// Bonds and memory. A Cell is a variable that is bonded and/or remembered.
#include "rt.h"
#include <string.h>

typedef struct Cell Cell;
typedef struct Bond Bond;
typedef struct { Cell **cells; Slot *vals; bool *known; int n; } Snapshot;
typedef struct { Slot own; Snapshot *snap; uint64_t tx; } Past;
struct Cell {
    Slot val;            // must stay first: solvers receive Cell** as Slot**
    bool known;          // offset 16, read directly by compiled code
    bool constant, remember;
    int nbonds, capbonds;
    const char *name;
    Bond **bonds;
    Past *past;
    int64_t npast, cappast, limit;
    uint64_t seen, fixed, changed;
};
_Static_assert(sizeof(Cell) <= 128 && offsetof(Cell, known) == 16, "layout used by codegen.c");
struct Bond {
    Cell **vars;
    void (**solve)(Cell **);     // one per variable; NULL if it can't be solved for it
    bool (*check)(Cell **);
    int n, lhs, line;            // lhs: variable alone on the left side, or -1
    const char *text;
    uint64_t seen, used;
};
static uint64_t stamp, tx;

void dn_cell_init(Cell *c, const char *name, bool remember, int64_t limit) {
    memset(c, 0, sizeof *c);
    c->name = name; c->remember = remember; c->limit = limit;
}
_Noreturn void dn_unknown(const char *name) { dn_fail("%s has no value yet", name); }

// Collect everything connected to c through bonds.
typedef struct { Cell **c; int n; Bond **b; int nb; } Group;
static Group group_of(Cell *c) {
    Group g = {0};
    int cc = 8, cb = 8;
    g.c = dn_alloc(8 * (size_t)cc, true); g.b = dn_alloc(8 * (size_t)cb, true);
    uint64_t s = ++stamp;
    c->seen = s; g.c[g.n++] = c;
    for (int i = 0; i < g.n; i++)
        for (int j = 0; j < g.c[i]->nbonds; j++) {
            Bond *b = g.c[i]->bonds[j];
            if (b->seen == s) continue;
            b->seen = s;
            if (g.nb == cb) { Bond **t = dn_alloc(16 * (size_t)cb, true); memcpy(t, g.b, 8 * (size_t)cb); g.b = t; cb *= 2; }
            g.b[g.nb++] = b;
            for (int k = 0; k < b->n; k++) {
                Cell *v = b->vars[k];
                if (v->constant || v->seen == s) continue;
                v->seen = s;
                if (g.n == cc) { Cell **t = dn_alloc(16 * (size_t)cc, true); memcpy(t, g.c, 8 * (size_t)cc); g.c = t; cc *= 2; }
                g.c[g.n++] = v;
            }
        }
    return g;
}
static void push_past(Cell *c, Slot own, Snapshot *snap) {
    if (c->limit && c->npast >= 2 * c->limit) {   // drop the oldest half
        memmove(c->past, c->past + (c->npast - c->limit), (size_t)c->limit * sizeof(Past));
        c->npast = c->limit;
        memset(c->past + c->npast, 0, (size_t)(c->cappast - c->npast) * sizeof(Past));
    }
    if (c->npast == c->cappast) {
        c->cappast = c->cappast ? c->cappast * 2 : 8;
        Past *p = dn_alloc((size_t)c->cappast * sizeof(Past), true);
        if (c->npast) memcpy(p, c->past, (size_t)c->npast * sizeof(Past));
        c->past = p;
    }
    c->past[c->npast++] = (Past){own, snap, tx};
}
static void solve_for(Bond *b, int k, uint64_t s) {
    Cell *t = b->vars[k];
    if (!b->solve[k]) dn_fail("can't work out %s from the bond on line %d (%s); if it is exact, try declaring it as real", t->name, b->line, b->text);
    b->solve[k](b->vars);
    if (!b->check(b->vars)) dn_fail("no value of %s fits the bond on line %d (%s)", t->name, b->line, b->text);
    t->known = true;
    t->fixed = t->changed = s;
}
// Push changes through the group until every bond holds again.
static void settle(Group g, uint64_t s) {
    for (;;) {
        bool progress = false;
        Bond *stuck = NULL;
        for (int i = 0; i < g.nb; i++) {
            Bond *b = g.b[i];
            if (b->used == s) continue;
            int unknown = 0, uk = -1, free = 0, fk = -1; bool touched = false;
            for (int k = 0; k < b->n; k++) {
                Cell *v = b->vars[k];
                if (v->constant) continue;
                touched |= v->changed == s;
                if (!v->known) { unknown++; uk = k; }
                else if (v->fixed != s) { free++; fk = k; }
            }
            if (!touched || unknown > 1) continue;
            if (unknown == 1) solve_for(b, uk, s);
            else if (!free) { if (!b->check(b->vars)) dn_fail("this contradicts the bond on line %d (%s)", b->line, b->text); }
            else if (free == 1) solve_for(b, fk, s);
            else if (b->lhs >= 0 && b->vars[b->lhs]->fixed != s) solve_for(b, b->lhs, s);
            else { stuck = b; continue; }
            b->used = s;
            progress = true;
        }
        if (progress) continue;
        if (stuck) {
            const char *a = NULL;
            for (int k = 0; k < stuck->n; k++) {
                Cell *v = stuck->vars[k];
                if (!v->constant && v->fixed != s) { a = v->name; break; }
            }
            dn_fail("more than one variable could change to satisfy the bond on line %d (%s).\n  Say what stays the same, for example: ... keeping %s", stuck->line, stuck->text, a);
        }
        return;
    }
}
void dn_cell_set(Cell *c, const Slot *v, Cell **keep, int nkeep) {
    tx++;
    if (!c->nbonds) {
        if (c->remember && c->known) push_past(c, c->val, NULL);
        c->val = *v; c->known = true;
        return;
    }
    Group g = group_of(c);
    Snapshot *snap = NULL;
    for (int i = 0; i < g.n && !snap; i++) if (g.c[i]->remember) {
        snap = dn_alloc(sizeof *snap, true);
        snap->cells = g.c; snap->n = g.n;
        snap->vals = dn_alloc(sizeof(Slot) * (size_t)g.n, true);
        snap->known = dn_alloc((size_t)g.n, false);
        for (int k = 0; k < g.n; k++) { snap->vals[k] = g.c[k]->val; snap->known[k] = g.c[k]->known; }
    }
    uint64_t s = ++stamp;
    c->val = *v; c->known = true;
    c->fixed = c->changed = s;
    for (int i = 0; i < nkeep; i++) keep[i]->fixed = s;
    settle(g, s);
    if (snap) for (int i = 0; i < g.n; i++)
        if (g.c[i]->remember && g.c[i]->changed == s && snap->known[i]) push_past(g.c[i], snap->vals[i], snap);
}
void dn_rewind(Cell *c, int64_t steps) {
    if (steps < 0) dn_fail("rewind can't go forward");
    if (steps > c->npast) steps = c->npast;
    if (c->limit && steps > c->limit) steps = c->limit;
    if (!steps) return;
    Past p = c->past[c->npast - steps];
    c->npast -= steps;
    c->val = p.own;
    if (!c->nbonds) return;
    Group g = group_of(c);
    uint64_t s = ++stamp;
    c->fixed = c->changed = s;
    if (p.snap) for (int i = 0; i < p.snap->n; i++) {
        Cell *k = p.snap->cells[i];
        k->val = p.snap->vals[i]; k->known = p.snap->known[i];
        k->fixed = k->changed = s;
    }
    for (int i = 0; i < g.n; i++) while (g.c[i]->npast && g.c[i]->past[g.c[i]->npast - 1].tx >= p.tx) g.c[i]->npast--;
    settle(g, s);
}
static int64_t avail(Cell *c) { return c->limit && c->npast > c->limit ? c->limit : c->npast; }
Slot *dn_before(Cell *c, int64_t n) {
    if (n == 0 && c->known) return &c->val;
    if (n < 0 || n > avail(c)) dn_fail("%s doesn't remember that far back (it has %ld earlier values)", c->name, avail(c));
    return &c->past[c->npast - n].own;
}
int64_t dn_changes(Cell *c) { return avail(c); }
List *dn_list(int64_t len, const char *desc);
List *dn_history(Cell *c, const char *desc) {
    int64_t n = avail(c), es = *desc == 'n' || *desc == 'v' || *desc == 'c' ? 16 : 8;
    List *l = dn_list(n + c->known, desc);
    for (int64_t i = 0; i < n; i++) memcpy(l->data + i * es, &c->past[c->npast - n + i].own, (size_t)es);
    if (c->known) memcpy(l->data + n * es, &c->val, (size_t)es);
    return l;
}
void dn_bond(Cell **vars, int n, void (**solve)(Cell **), bool (*check)(Cell **), int lhs, int line, const char *text) {
    Bond *b = dn_alloc(sizeof *b, true);
    b->vars = dn_alloc(8 * (size_t)n, true);
    for (int i = 0; i < n; i++) {
        Cell *c = b->vars[i] = vars[i];
        if (c->constant) {   // copy constants: the bond outlives the statement
            b->vars[i] = dn_alloc(sizeof(Cell), true);
            *b->vars[i] = *c;
            continue;
        }
        if (c->nbonds == c->capbonds) {
            c->capbonds = c->capbonds ? c->capbonds * 2 : 4;
            Bond **t = dn_alloc(8 * (size_t)c->capbonds, true);
            if (c->nbonds) memcpy(t, c->bonds, 8 * (size_t)c->nbonds);
            c->bonds = t;
        }
        c->bonds[c->nbonds++] = b;
    }
    b->solve = solve; b->check = check; b->n = n; b->lhs = lhs; b->line = line; b->text = text;
    int unknown = 0, uk = -1, first = -1;
    for (int i = 0; i < n; i++) {
        Cell *c = b->vars[i];
        if (c->constant) continue;
        if (first < 0) first = i;
        if (!c->known) { unknown++; uk = i; }
    }
    if (first < 0 || unknown > 1) return;
    int k = unknown ? uk : lhs;
    if (!unknown && b->check(b->vars)) return;
    if (k < 0) dn_fail("the current values don't satisfy this bond (%s)", text);
    uint64_t s = ++stamp;
    for (int i = 0; i < n; i++) if (!b->vars[i]->constant && i != k) b->vars[i]->fixed = s;
    solve_for(b, k, s);
    b->used = s;
    settle(group_of(b->vars[k]), s);
}
void dn_const_cell(Cell *c, const Slot *v) { memset(c, 0, sizeof *c); c->val = *v; c->known = c->constant = true; }
