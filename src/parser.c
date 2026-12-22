#include "denic.h"
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

static Token *t;   // current token
static const char *text_start;
static Func *funcs, **funcs_end;
static int nesting;

static bool is(const char *s) { return (t->kind == T_OP || t->kind == T_KW) && !strcmp(t->s, s); }
static bool accept(const char *s) { if (is(s)) { t++; return true; } return false; }
static void expect(const char *s) { if (!accept(s)) error_at(t->pos, "expected '%s' here, found %s", s, t->s); }
static char *ident(const char *what) {
    if (t->kind == T_KW) error_at(t->pos, "'%s' is a DeniC keyword, so it can't be used as %s", t->s, what);
    if (t->kind != T_ID) error_at(t->pos, "expected %s here, found %s", what, t->s);
    return (t++)->s;
}
static void skip_nl(void) { while (t->kind == T_NL) t++; }
static void end_stmt(void) {
    if (t->kind == T_NL) t++;
    else if (!is("}") && t->kind != T_EOF) error_at(t->pos, "I didn't expect '%s' here", t->s);
}
#define PUSH(arr, n, v) do { \
        if (!((n) & ((n) - 1))) { void *_u = xalloc(sizeof *(arr) * (size_t)((n) ? (n) * 2 : 1)); if (n) memcpy(_u, arr, sizeof *(arr) * (size_t)(n)); arr = _u; } \
        (arr)[(n)++] = (v); } while (0)

static Expr *expr(void);
static Expr *unary(void);

static Expr *text_expr(Token *tok) {
    // "a {x} b" becomes an E_INTERP of pieces
    Expr *e = mk(E_INTERP, tok->pos);
    char *buf = xalloc(strlen(tok->s) + 1); int len = 0;
    const char *p = tok->s;
    #define FLUSH() do { if (len) { Expr *x = mk(E_TEXT, tok->pos); x->s = fmt_str("%s", buf); PUSH(e->args, e->n, x); memset(buf, 0, (size_t)len); len = 0; } } while (0)
    while (*p) {
        if (*p == '\\' && p[1]) {
            p++;
            buf[len++] = *p == 'n' ? '\n' : *p == 't' ? '\t' : *p;
            p++;
        } else if (*p == '{') {
            const char *s = ++p; int d = 1; bool str = false;
            for (; *p; p++) {
                if (*p == '"') str = !str;
                else if (!str && *p == '{') d++;
                else if (!str && *p == '}' && !--d) break;
            }
            Pos pos = {tok->pos.line, tok->pos.col + 1 + (int)(s - tok->s)};
            if (!*p) error_at(pos, "this { is never closed; write \\{ for a plain brace");
            FLUSH();
            char *in = xalloc((size_t)(p - s) + 1); memcpy(in, s, (size_t)(p - s));
            PUSH(e->args, e->n, parse_embedded(in, pos));
            p++;
        } else buf[len++] = *p++;
    }
    FLUSH();
    if (!e->n) { Expr *x = mk(E_TEXT, tok->pos); x->s = ""; return x; }
    if (e->n == 1 && e->args[0]->kind == E_TEXT) return e->args[0];
    return e;
}
static Expr *primary(void) {
    Token *k = t;
    if (++nesting > 500) error_at(k->pos, "this expression is nested too deeply");
    Expr *e;
    if (k->kind == T_NUM) { t++; e = mk(E_NUM, k->pos); e->s = k->s; }
    else if (k->kind == T_TEXT) { t++; e = text_expr(k); }
    else if (accept("true") || accept("false")) { e = mk(E_BOOL, k->pos); e->op = k->s[0] == 't'; }
    else if (k->kind == T_ID) { t++; e = mk_id(k->s, k->pos); e->primes = k->primes; }
    else if (accept("(")) { e = expr(); expect(")"); }
    else if (accept("[")) {
        e = mk(E_LIST, k->pos);
        while (!is("]")) { Expr *x = expr(); PUSH(e->args, e->n, x); if (!accept(",")) break; }
        expect("]");
    } else if (accept("if")) {
        e = mk(E_IF, k->pos);
        e->a = expr(); skip_nl(); expect("then"); skip_nl();
        e->b = expr(); skip_nl(); expect("else"); skip_nl();
        e->c = expr();
    } else error_at(k->pos, "expected a value here, found %s", k->s);
    nesting--;
    return e;
}
static Expr *postfix(void) {
    Expr *e = primary();
    for (;;) {
        Token *k = t;
        if (is("(") && t->tight && (e->kind == E_ID || e->kind == E_FIELD)) {
            t++;
            Expr *c = mk(E_CALL, k->pos); c->a = e; c->pos = e->pos;
            while (!is(")")) { Expr *x = expr(); PUSH(c->args, c->n, x); if (!accept(",")) break; }
            expect(")");
            e = c;
        } else if (is("[") && t->tight) {
            t++;
            Expr *c = mk(E_INDEX, k->pos); c->a = e; c->b = expr();
            if (accept(",")) c->c = expr();
            expect("]");
            e = c;
        } else if (is(".")) {
            t++;
            Expr *c = mk(E_FIELD, t->pos); c->a = e;
            if (t->kind != T_ID) error_at(t->pos, "expected a name after '.'");
            c->s = (t++)->s;
            e = c;
        } else if (is("!") && t->tight) { t++; Expr *c = mk(E_FACT, k->pos); c->a = e; e = c; }
        else return e;
    }
}
static Expr *power(void) {
    bool num = t->kind == T_NUM;
    Expr *e = postfix();
    if (accept("^")) { skip_nl(); e = mk_bin(OP_POW, e, unary()); }
    // 2x and 3(x + 1): a number directly followed by a name or bracket multiplies
    else if (num && e->kind == E_NUM && t->tight && (t->kind == T_ID || is("("))) e = mk_bin(OP_MUL, e, power());
    return e;
}
static Expr *unary(void) {
    Token *k = t;
    if (++nesting > 500) error_at(k->pos, "this expression is nested too deeply");
    Expr *e;
    if (accept("-")) { e = mk(E_NEG, k->pos); e->a = unary(); }
    else if (accept("+")) e = unary();
    else e = power();
    nesting--;
    return e;
}
static Expr *product(void) {
    Expr *e = unary();
    while (is("*") || is("/") || is("%")) { int op = (t++)->s[0]; skip_nl(); e = mk_bin(op, e, unary()); }
    return e;
}
static Expr *sum(void) {
    Expr *e = product();
    while (is("+") || is("-")) { int op = (t++)->s[0]; skip_nl(); e = mk_bin(op, e, product()); }
    return e;
}
static Expr *range(void) {
    Expr *e = sum();
    if (is("..") || is("..<")) {
        Expr *r = mk(E_RANGE, t->pos);
        r->op = t->s[2] == '<'; t++;
        r->a = e; r->b = sum();
        return r;
    }
    return e;
}
static int cmp_op(void) {
    static const char *s[] = {"<", "<=", ">", ">=", "==", "!="};
    for (int i = 0; i < 6; i++) if (is(s[i])) return OP_LT + i;
    return 0;
}
static Expr *comparison(void) {
    Expr *e = range();
    int op = cmp_op();
    if (!op) return e;
    Pos p = t->pos;
    t++; skip_nl();
    Expr *b = range();
    if (!cmp_op()) return mk_bin(op, e, b);
    Expr *c = mk(E_CHAIN, p);    // 0 < x < 10
    int no = 0;
    PUSH(c->args, c->n, e); PUSH(c->args, c->n, b); PUSH(c->ops, no, op);
    while ((op = cmp_op())) { t++; skip_nl(); Expr *x = range(); PUSH(c->args, c->n, x); PUSH(c->ops, no, op); }
    return c;
}
static Expr *not_expr(void) {
    Token *k = t;
    if (accept("not")) { Expr *e = mk(E_NOT, k->pos); e->a = not_expr(); return e; }
    return comparison();
}
static Expr *and_expr(void) {
    Expr *e = not_expr();
    while (accept("and")) { skip_nl(); e = mk_bin(OP_AND, e, not_expr()); }
    return e;
}
static Expr *expr(void) {
    Expr *e = and_expr();
    while (accept("or")) { skip_nl(); e = mk_bin(OP_OR, e, and_expr()); }
    return e;
}
Expr *parse_embedded(const char *s, Pos pos) {
    Token *save = t; int n;
    t = lex(s, pos, &n);
    Expr *e = expr();
    if (t->kind != T_NL) error_at(t->pos, "I didn't expect '%s' inside { }", t->s);
    t = save;
    return e;
}

static TypeRef *type(void) {
    TypeRef *r = xalloc(sizeof *r);
    r->pos = t->pos;
    if (accept("[")) { r->elem = type(); expect("]"); }
    else r->name = ident("a type");
    return r;
}
static Stmt *stmt(void);
static Stmt *new_stmt(StmtKind k) { Stmt *s = xalloc(sizeof *s); s->kind = k; s->pos = t->pos; return s; }
static Stmt *block(void) {
    Stmt *b = new_stmt(S_BLOCK);
    skip_nl();
    expect("{");
    for (skip_nl(); !is("}"); skip_nl()) {
        if (t->kind == T_EOF) error_at(b->pos, "this { is never closed");
        Stmt *s = stmt();
        PUSH(b->list, b->nlist, s);
    }
    t++;
    return b;
}
static void names(Stmt *s) {
    int n = 0;
    do { PUSH(s->npos, n, t->pos); char *nm = ident("a variable name"); PUSH(s->names, s->n, nm); } while (accept(","));
}
static Stmt *if_stmt(void) {
    Stmt *s = new_stmt(S_IF); t++;
    s->a = expr(); s->body = block();
    Token *k = t;
    skip_nl();
    if (accept("else")) s->other = is("if") ? if_stmt() : block();
    else t = k;
    return s;
}
static Stmt *stmt(void) {
    Stmt *s = new_stmt(S_EXPR);
    if (is("remember") || is("var")) {
        s->kind = S_VAR;
        if (accept("remember")) {
            s->remember = true;
            if (t->kind == T_NUM) {
                s->limit = atol(t->s);
                if (s->limit < 1 || strpbrk(t->s, ".eE")) error_at(t->pos, "remember needs a whole number of steps, at least 1");
                t++;
            }
        }
        expect("var"); names(s);
        if (accept(":")) s->type = type();
        if (accept("=")) { skip_nl(); s->a = expr(); }
        if (!s->type && !s->a) error_at(s->pos, "give %s a type or a value, for example: var %s: real", s->names[0], s->names[0]);
    } else if (accept("let")) {
        s->kind = S_LET; names(s);
        if (s->n > 1) error_at(s->npos[1], "let defines one name at a time");
        if (accept(":")) s->type = type();
        expect("="); skip_nl(); s->a = expr();
    } else if (accept("bond")) {
        s->kind = S_BOND;
        Pos p = t->pos;
        Token *first = t;
        Expr *e = expr();
        if (e->kind != E_BIN || e->op != OP_EQ) error_at(p, "a bond is an equation, for example: bond f == c * 9/5 + 32");
        s->a = e->a; s->b = e->b;
        // keep the source text for messages
        const char *q = src_text; int l = 1;
        while (l < first->pos.line) if (*q++ == '\n') l++;
        q += first->pos.col - 1;
        size_t len = strcspn(q, "\n;");
        const char *cm = strstr(q, "//");
        if (cm && (size_t)(cm - q) < len) len = (size_t)(cm - q);
        while (len && (q[len - 1] == ' ' || q[len - 1] == '\r' || q[len - 1] == '\t')) len--;
        s->text = fmt_str("%.*s", (int)len, q);
    } else if (is("if")) return if_stmt();
    else if (accept("while")) { s->kind = S_WHILE; s->a = expr(); s->body = block(); return s; }
    else if (accept("for")) { s->kind = S_FOR; names(s); expect("in"); s->a = expr(); s->body = block(); return s; }
    else if (accept("repeat")) { s->kind = S_REPEAT; s->body = block(); skip_nl(); expect("until"); s->a = expr(); }
    else if (accept("return")) { s->kind = S_RETURN; if (t->kind != T_NL && !is("}")) s->a = expr(); }
    else if (accept("break")) s->kind = S_BREAK;
    else if (accept("continue")) s->kind = S_CONTINUE;
    else if (accept("rewind")) { s->kind = S_REWIND; names(s); if (accept("by")) s->a = expr(); }
    else if (is("fn") || is("divide") || is("extern")) error_at(t->pos, "functions can't be defined inside other blocks");
    else {
        s->a = expr();
        static const char *ops[] = {"=", "+=", "-=", "*=", "/="};
        for (int i = 0; i < 5; i++) if (is(ops[i])) {
            t++; skip_nl();
            s->kind = S_SET; s->op = i ? ops[i][0] : 0;
            s->b = expr();
            if (accept("keeping")) names(s);
            break;
        }
    }
    end_stmt();
    return s;
}
static Func *new_func(FuncKind k, Pos p) {
    Func *f = xalloc(sizeof *f);
    f->kind = k; f->pos = p;
    *funcs_end = f; funcs_end = &f->next;
    return f;
}
static void check_dup(Func *f) {
    for (Func *g = funcs; g != f; g = g->next) if (!strcmp(g->name, f->name)) error_at(f->pos, "%s is already defined on line %d", f->name, g->pos.line);
}
static void params(Func *f, bool typed) {
    int nt = 0;
    expect("(");
    while (!is(")")) {
        char *nm = ident("a parameter name");
        for (int i = 0; i < f->n; i++) if (!strcmp(f->params[i], nm)) error_at(t[-1].pos, "two parameters are both called %s", nm);
        PUSH(f->params, f->n, nm);
        if (typed) { expect(":"); TypeRef *r = type(); PUSH(f->ptypes, nt, r); }
        if (!accept(",")) break;
    }
    expect(")");
}
static Stmt *arm(void) {   // => expression, or => { block }
    expect("=>");
    if (is("{")) { Stmt *b = block(); return b; }
    Stmt *b = new_stmt(S_BLOCK), *r = new_stmt(S_RETURN);
    r->a = expr();
    PUSH(b->list, b->nlist, r);
    return b;
}
static bool math_def(void) {   // name(a, b) = ...
    if (t->kind != T_ID || t[1].kind != T_OP || strcmp(t[1].s, "(")) return false;
    Token *k = t + 2;
    while (k->kind == T_ID) { k++; if (k->kind == T_OP && !strcmp(k->s, ",")) k++; else break; }
    return k > t + 2 && k->kind == T_OP && !strcmp(k->s, ")") && k[1].kind == T_OP && !strcmp(k[1].s, "=");
}
Func *find_func(const char *name) {
    for (Func *f = funcs; f; f = f->next) if (!strcmp(f->name, name)) return f;
    return NULL;
}
Program parse(const char *text) {
    int n;
    text_start = text;
    funcs = NULL; funcs_end = &funcs;
    t = lex(text, (Pos){1, 1}, &n);
    Stmt *top = new_stmt(S_BLOCK);
    for (skip_nl(); t->kind != T_EOF; skip_nl()) {
        Pos p = t->pos;
        if (accept("fn")) {
            Func *f = new_func(F_FN, p); f->name = ident("a function name"); check_dup(f);
            params(f, true);
            if (accept("->")) f->ret = type();
            f->body = block();
        } else if (accept("extern")) {
            Func *f = new_func(F_EXTERN, p);
            if (t->kind != T_TEXT) error_at(t->pos, "expected a library name, for example: extern \"m\" fn cbrt(x: real) -> real");
            f->lib = (t++)->s;
            expect("fn"); f->name = ident("a function name"); check_dup(f);
            params(f, true);
            if (accept("->")) f->ret = type();
        } else if (accept("divide")) {
            Func *f = new_func(F_DIVIDE, p); f->name = ident("a function name"); check_dup(f);
            params(f, true);
            if (!f->n || !f->ptypes[0]->elem) error_at(p, "divide needs a list as its first parameter, for example: divide %s(a: [num]) -> num", f->name);
            expect("->"); f->ret = type();
            skip_nl(); expect("{");
            for (skip_nl(); !is("}"); skip_nl()) {
                Pos q = t->pos;
                char *w = ident("none, one or two");
                Stmt **slot;
                if (!strcmp(w, "none")) slot = &f->none;
                else if (!strcmp(w, "one")) { f->onev = ident("a name for the item"); slot = &f->one; }
                else if (!strcmp(w, "two")) { f->lv = ident("a name for the left half"); expect(","); f->rv = ident("a name for the right half"); slot = &f->two; }
                else error_at(q, "divide has the cases none, one and two, not '%s'", w);
                if (*slot) error_at(q, "'%s' is written twice", w);
                *slot = arm();
                end_stmt();
            }
            t++;
            if (!f->one || !f->two) error_at(p, "divide %s needs both a 'one' and a 'two' case", f->name);
        } else if (math_def()) {
            Func *f = new_func(F_MATH, p); f->name = ident("a function name"); check_dup(f);
            params(f, false);
            expect("="); skip_nl();
            f->expr = expr();
            end_stmt();
        } else { Stmt *s = stmt(); PUSH(top->list, top->nlist, s); }
    }
    return (Program){funcs, top};
}
