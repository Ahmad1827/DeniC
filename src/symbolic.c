// Symbolic math: derivatives, simplification, and solving equations backwards.
#include "denic.h"
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

Expr *mk(ExprKind k, Pos p) { Expr *e = xalloc(sizeof *e); e->kind = k; e->pos = p; return e; }
Expr *mk_bin(int op, Expr *a, Expr *b) { Expr *e = mk(E_BIN, a->pos); e->op = op; e->a = a; e->b = b; return e; }
Expr *mk_num(long n, Pos p) {
    Expr *e = mk(E_NUM, p); e->s = fmt_str("%ld", labs(n));
    if (n < 0) { Expr *m = mk(E_NEG, p); m->a = e; return m; }
    return e;
}
Expr *mk_id(const char *name, Pos p) { Expr *e = mk(E_ID, p); e->s = (char *)name; return e; }
Expr *mk_call(const char *f, Pos p, int n, ...) {
    Expr *e = mk(E_CALL, p); e->a = mk_id(f, p); e->n = n; e->args = xalloc(sizeof(Expr *) * (size_t)n);
    va_list ap; va_start(ap, n);
    for (int i = 0; i < n; i++) e->args[i] = va_arg(ap, Expr *);
    va_end(ap);
    return e;
}
static Expr *neg(Expr *a) { Expr *e = mk(E_NEG, a->pos); e->a = a; return e; }
#define ADD(a, b) mk_bin(OP_ADD, a, b)
#define SUB(a, b) mk_bin(OP_SUB, a, b)
#define MUL(a, b) mk_bin(OP_MUL, a, b)
#define DIV(a, b) mk_bin(OP_DIV, a, b)
#define POW(a, b) mk_bin(OP_POW, a, b)
#define N(k) mk_num(k, e->pos)

static bool small_int(Expr *e, long *v) {
    if (e->kind == E_NEG && small_int(e->a, v)) { *v = -*v; return true; }
    if (e->kind != E_NUM || strlen(e->s) > 8 || strspn(e->s, "0123456789") != strlen(e->s)) return false;
    *v = atol(e->s);
    return true;
}

Expr *simplify(Expr *e) {
    if (!e) return e;
    Expr *r = mk(e->kind, e->pos);
    *r = *e;
    r->a = simplify(e->a); r->b = simplify(e->b); r->c = simplify(e->c);
    if (e->n) {
        r->args = xalloc(sizeof(Expr *) * (size_t)e->n);
        for (int i = 0; i < e->n; i++) r->args[i] = simplify(e->args[i]);
    }
    e = r;
    if (e->kind == E_NEG) { long v; if (e->a->kind == E_NEG) return e->a->a; if (small_int(e->a, &v) && v == 0) return e->a; }
    if (e->kind != E_BIN) return e;
    long x, y;
    bool cx = small_int(e->a, &x), cy = small_int(e->b, &y);
    if (cx && cy) switch (e->op) {
        case OP_ADD: return N(x + y);
        case OP_SUB: return N(x - y);
        case OP_MUL: return N(x * y);
        default: break;
    }
    switch (e->op) {
        case OP_ADD: if (cx && !x) return e->b; if (cy && !y) return e->a; break;
        case OP_SUB: if (cy && !y) return e->a; if (cx && !x) return neg(e->b); break;
        case OP_MUL:
            if ((cx && !x) || (cy && !y)) return N(0);
            if (cx && x == 1) return e->b;
            if (cy && y == 1) return e->a;
            if (cy && !cx) return simplify(MUL(e->b, e->a));   // numbers first
            if (cx && e->a->kind == E_NUM && e->b->kind == E_BIN && e->b->op == OP_MUL && small_int(e->b->a, &y) && labs(x) < 10000 && labs(y) < 10000) return MUL(N(x * y), e->b->b);
            break;
        case OP_DIV: if (cx && !x) return N(0); if (cy && y == 1) return e->a; break;
        case OP_POW: if (cy && y == 1) return e->a; if (cy && y == 0) return N(1); break;
        default: break;
    }
    return e;
}
int count_var(Expr *e, const char *v) {
    if (!e) return 0;
    if (e->kind == E_ID) return !strcmp(e->s, v);
    int n = e->kind == E_CALL && e->a->kind == E_ID ? 0 : count_var(e->a, v);
    n += count_var(e->b, v) + count_var(e->c, v);
    for (int i = 0; i < e->n; i++) n += count_var(e->args[i], v);
    return n;
}
static Expr *substitute(Expr *e, char **names, Expr **with, int n) {
    if (!e) return e;
    if (e->kind == E_MATCH || e->kind == E_LAMBDA) error_at(e->pos, "I can't differentiate through this");
    if (e->kind == E_ID) { for (int i = 0; i < n; i++) if (!strcmp(e->s, names[i])) return with[i]; return e; }
    Expr *r = mk(e->kind, e->pos);
    *r = *e;
    if (!(e->kind == E_CALL && e->a->kind == E_ID)) r->a = substitute(e->a, names, with, n);
    r->b = substitute(e->b, names, with, n); r->c = substitute(e->c, names, with, n);
    if (e->n) {
        r->args = xalloc(sizeof(Expr *) * (size_t)e->n);
        for (int i = 0; i < e->n; i++) r->args[i] = substitute(e->args[i], names, with, n);
    }
    return r;
}
static int diff_depth;
Expr *differentiate(Expr *e, const char *v) {
    if (!count_var(e, v)) return N(0);
    if (++diff_depth > 200) error_at(e->pos, "I can't differentiate this function: it calls itself");
    Expr *r = NULL, *a = e->a, *b = e->b;
#define D(x) differentiate(x, v)
    switch (e->kind) {
        case E_ID: r = N(1); break;
        case E_NEG: r = neg(D(a)); break;
        case E_IF: r = mk(E_IF, e->pos); r->a = a; r->b = D(b); r->c = D(e->c); break;
        case E_BIN: switch (e->op) {
            case OP_ADD: r = ADD(D(a), D(b)); break;
            case OP_SUB: r = SUB(D(a), D(b)); break;
            case OP_MUL: r = ADD(MUL(D(a), b), MUL(a, D(b))); break;
            case OP_DIV: r = count_var(b, v) ? DIV(SUB(MUL(D(a), b), MUL(a, D(b))), POW(b, N(2))) : DIV(D(a), b); break;
            case OP_POW:
                if (!count_var(b, v)) r = MUL(MUL(b, POW(a, simplify(SUB(b, N(1))))), D(a));
                else if (!count_var(a, v)) r = MUL(MUL(e, mk_call("ln", e->pos, 1, a)), D(b));
                else r = MUL(e, ADD(MUL(D(b), mk_call("ln", e->pos, 1, a)), DIV(MUL(b, D(a)), a)));
                break;
            default: break;
        } break;
        case E_CALL: {
            if (a->kind != E_ID) break;
            Func *f = find_func(a->s);
            if (f && f->kind == F_MATH && f->n == e->n) {
                if (f->n == 1) {   // chain rule
                    Expr *c = mk_call(f->name, e->pos, 1, e->args[0]);
                    c->a->primes = a->primes + 1;
                    r = MUL(c, D(e->args[0]));
                } else if (!a->primes) r = D(substitute(f->expr, f->params, e->args, f->n));
                break;
            }
            if (f || e->n != 1) break;
            Expr *u = e->args[0], *o = NULL;
#define IS(name) (!strcmp(a->s, name))
#define C(f, x) mk_call(f, e->pos, 1, x)
            if (IS("sin")) o = C("cos", u);
            else if (IS("cos")) o = neg(C("sin", u));
            else if (IS("tan")) o = DIV(N(1), POW(C("cos", u), N(2)));
            else if (IS("asin")) o = DIV(N(1), C("sqrt", SUB(N(1), POW(u, N(2)))));
            else if (IS("acos")) o = DIV(N(-1), C("sqrt", SUB(N(1), POW(u, N(2)))));
            else if (IS("atan")) o = DIV(N(1), ADD(N(1), POW(u, N(2))));
            else if (IS("sinh")) o = C("cosh", u);
            else if (IS("cosh")) o = C("sinh", u);
            else if (IS("tanh")) o = SUB(N(1), POW(e, N(2)));
            else if (IS("exp")) o = e;
            else if (IS("ln")) o = DIV(N(1), u);
            else if (IS("log10")) o = DIV(N(1), MUL(u, C("ln", N(10))));
            else if (IS("sqrt")) o = DIV(N(1), MUL(N(2), e));
            else if (IS("abs")) o = DIV(u, e);
            else if (IS("real")) o = C("real", N(1));
            if (o) r = MUL(o, D(u));
            break;
        }
        default: break;
    }
    if (!r) error_at(e->pos, "I don't know how to differentiate this");
    diff_depth--;
    return simplify(r);
}
Func *derivative_of(Func *f, int order, Pos p) {
    if (f->kind != F_MATH || f->n != 1) error_at(p, "only functions of one variable written as %s(x) = ... have derivatives", f->name);
    for (; order > 0; order--) {
        if (!f->deriv) {
            Func *d = xalloc(sizeof *d);
            *d = *f;
            d->cg = NULL; d->deriv = NULL; d->next = NULL;
            d->name = fmt_str("%s'", f->name);
            d->expr = differentiate(f->expr, f->params[0]);
            f->deriv = d;
        }
        f = f->deriv;
    }
    return f;
}
Expr *invert(Expr *lhs, Expr *rhs, const char *v) {
    int l = count_var(lhs, v), r = count_var(rhs, v);
    if (l + r != 1) return NULL;
    Expr *e = l ? lhs : rhs, *o = l ? rhs : lhs;
    while (e->kind != E_ID) {
        if (e->kind == E_NEG) { o = neg(o); e = e->a; continue; }
        if (e->kind == E_BIN) {
            bool left = count_var(e->a, v);
            Expr *x = left ? e->b : e->a;   // the side without the variable
            switch (e->op) {
                case OP_ADD: o = SUB(o, x); break;
                case OP_SUB: o = left ? ADD(o, x) : SUB(x, o); break;
                case OP_MUL: o = DIV(o, x); break;
                case OP_DIV: o = left ? MUL(o, x) : DIV(x, o); break;
                case OP_POW: o = left ? mk_call("__root", e->pos, 3, o, x, mk_id(v, e->pos)) : DIV(mk_call("ln", e->pos, 1, o), mk_call("ln", e->pos, 1, x)); break;
                default: return NULL;
            }
            e = left ? e->a : e->b;
            continue;
        }
        if (e->kind == E_CALL && e->a->kind == E_ID && e->n == 1 && !e->a->primes && !find_func(e->a->s)) {
            const char *f = e->a->s;
            if (!strcmp(f, "sqrt")) o = POW(o, N(2));
            else if (!strcmp(f, "exp")) o = mk_call("ln", e->pos, 1, o);
            else if (!strcmp(f, "ln")) o = mk_call("exp", e->pos, 1, o);
            else if (strcmp(f, "real")) return NULL;
            e = e->args[0];
            continue;
        }
        return NULL;
    }
    return o;
}

// ---------- readable formulas ----------
static int level(Expr *e) {
    if (e->kind == E_NEG) return 2;
    if (e->kind == E_IF || e->kind == E_LAMBDA || e->kind == E_CHAIN || e->kind == E_NOT || e->kind == E_RANGE) return 0;
    if (e->kind != E_BIN) return 5;
    switch (e->op) { case OP_ADD: case OP_SUB: return 1; case OP_MUL: case OP_DIV: case OP_MOD: return 2; case OP_POW: return 4; default: return 0; }
}
static char *at_level(Expr *e, int min) { char *s = formula(e); return level(e) < min ? fmt_str("(%s)", s) : s; }
char *formula(Expr *e) {
    static const char *ops[] = {"<", "<=", ">", ">=", "==", "!=", "and", "or"};
    switch (e->kind) {
        case E_NUM: return e->s;
        case E_BOOL: return e->op ? "true" : "false";
        case E_TEXT: return fmt_str("\"%s\"", e->s);
        case E_ID: return e->s;
        case E_NEG: return fmt_str("-%s", at_level(e->a, 2));
        case E_NOT: return fmt_str("not %s", at_level(e->a, 1));
        case E_FACT: return fmt_str("%s!", at_level(e->a, 5));
        case E_IF: return fmt_str("if %s then %s else %s", formula(e->a), formula(e->b), formula(e->c));
        case E_FIELD: return fmt_str("%s.%s", at_level(e->a, 5), e->s);
        case E_INDEX: return e->c ? fmt_str("%s[%s, %s]", at_level(e->a, 5), formula(e->b), formula(e->c)) : fmt_str("%s[%s]", at_level(e->a, 5), formula(e->b));
        case E_CALL: case E_LIST: {
            char *s = e->kind == E_CALL ? fmt_str("%s%.*s(", formula(e->a), e->a->primes, "''''''''''''''''") : "[";
            for (int i = 0; i < e->n; i++) s = fmt_str("%s%s%s", s, i ? ", " : "", formula(e->args[i]));
            return fmt_str("%s%s", s, e->kind == E_CALL ? ")" : "]");
        }
        case E_BIN: {
            int l = level(e);
            if (e->op == OP_POW) return fmt_str("%s^%s", at_level(e->a, 5), at_level(e->b, 5));
            if (e->op == OP_MUL && e->a->kind == E_NUM && (e->b->kind == E_ID || e->b->kind == E_CALL || (e->b->kind == E_BIN && e->b->op == OP_POW && (e->b->a->kind == E_ID || e->b->a->kind == E_CALL))))
                return fmt_str("%s%s", e->a->s, formula(e->b));   // 3x^2
            // a number written against a name binds tighter than /, so keep the reading unambiguous
            if (e->op == OP_DIV) return fmt_str("%s / %s", at_level(e->a, 2), at_level(e->b, 3));
            char op[2] = {(char)e->op, 0};
            return fmt_str("%s %s %s", at_level(e->a, l), e->op >= 256 ? ops[e->op - 256] : op, at_level(e->b, e->op == OP_SUB || e->op == OP_MOD ? l + 1 : l));
        }
        default: error_at(e->pos, "this can't be shown as a formula");
    }
}
