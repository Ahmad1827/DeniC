// DeniC code generator: type checks the program and emits LLVM IR.
#include "denic.h"
#include "../runtime/color.h"
#include <llvm-c/Analysis.h>
#include <llvm-c/Core.h>
#include <llvm-c/IRReader.h>
#include <llvm-c/Target.h>
#include <llvm-c/TargetMachine.h>
#include <llvm-c/Transforms/PassBuilder.h>
#include <math.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef LLVMValueRef V;
typedef LLVMTypeRef LT;
typedef LLVMBasicBlockRef BB;

// ---------- types ----------
typedef enum { K_NONE, K_NUM, K_REAL, K_BOOL, K_TEXT, K_VEC2, K_MAT, K_LIST, K_EMPTY, K_CINT, K_CFLOAT, K_COMPLEX, K_STRUCT, K_MAP, K_COLOR, K_ART } Kind;
typedef struct Type { Kind k; struct Type *elem, *key, *next; char *name, *desc; LT ll; TypeDef *def; } Type;
static Type NONE = {.k = K_NONE, .name = "nothing"}, NUM = {.k = K_NUM, .name = "num", .desc = "n"}, REAL = {.k = K_REAL, .name = "real", .desc = "r"},
    BOOL = {.k = K_BOOL, .name = "bool", .desc = "b"}, TEXT = {.k = K_TEXT, .name = "text", .desc = "t"}, VEC2 = {.k = K_VEC2, .name = "vec2", .desc = "v"},
    MAT = {.k = K_MAT, .name = "mat", .desc = "m"}, EMPTY = {.k = K_EMPTY, .name = "an empty list", .desc = "[n"},
    COMPLEX = {.k = K_COMPLEX, .name = "complex", .desc = "c"}, COLOR = {.k = K_COLOR, .name = "color", .desc = "k"}, ART = {.k = K_ART, .name = "art", .desc = "a"}, CINT = {.k = K_CINT, .name = "int"}, CFLOAT = {.k = K_CFLOAT, .name = "float"};
static Type *lists, *maps;
static Program *prog;
typedef struct { Type *t; V v; } Val;

static LLVMContextRef C;
static LLVMModuleRef M;
static LLVMBuilderRef B;
static LT i1, i8, i32, i64, f64, ptr, tnum, tvec2, tcell, tlist, tvoid;
static LinkInfo info;

static Type *list_of(Type *e) {
    for (Type *l = lists; l; l = l->next) if (l->elem == e) return l;
    Type *l = xalloc(sizeof *l);
    *l = (Type){.k = K_LIST, .elem = e, .next = lists, .ll = ptr, .name = fmt_str("[%s]", e->name), .desc = fmt_str("[%s", e->desc)};
    return lists = l;
}
static Type *map_of(Type *k, Type *v) {
    for (Type *m = maps; m; m = m->next) if (m->key == k && m->elem == v) return m;
    Type *m = xalloc(sizeof *m);
    *m = (Type){.k = K_MAP, .key = k, .elem = v, .next = maps, .ll = ptr, .name = fmt_str("{%s: %s}", k->name, v->name), .desc = fmt_str("{%s%s", k->desc, v->desc)};
    return maps = m;
}
static bool is_ref(Type *t) { return t->k == K_LIST || t->k == K_MAP || t->k == K_STRUCT || t->k == K_ART; }
static Type *resolve(TypeRef *r, bool ext) {
    if (!r) return &NONE;
    if (r->key) {
        Type *k = resolve(r->key, false);
        if (k->k != K_NUM && k->k != K_TEXT) error_at(r->key->pos, "map keys must be num or text, not %s", k->name);
        return map_of(k, resolve(r->elem, false));
    }
    if (r->elem) return list_of(resolve(r->elem, false));
    Type *all[] = {&NUM, &REAL, &BOOL, &TEXT, &VEC2, &MAT, &COMPLEX, &COLOR, &ART};
    for (TypeDef *d = prog->types; d; d = d->next) if (!strcmp(d->name, r->name)) return d->cg;
    for (int i = 0; i < 9; i++) if (!strcmp(all[i]->name, r->name)) return all[i];
    if (ext && !strcmp(r->name, "int")) return &CINT;
    if (ext && !strcmp(r->name, "float")) return &CFLOAT;
    if (!strcmp(r->name, "vec")) return list_of(&REAL);
    if (!strcmp(r->name, "int") || !strcmp(r->name, "float"))
        error_at(r->pos, "DeniC has 'num' (exact) and 'real' (fast, approximate) instead of '%s'", r->name);
    error_at(r->pos, "I don't know the type '%s'; the types are num, real, complex, bool, text, color, art, vec2, vec, mat, lists like [num], maps like {text: num}, and your own structs and enums", r->name);
}
static int stride(Type *t) { return t->k == K_NUM || t->k == K_VEC2 || t->k == K_COMPLEX || t->k == K_COLOR ? 16 : 8; }

// ---------- symbols and function context ----------
typedef enum { Y_VALUE, Y_MEM, Y_CELL } SymKind;
typedef struct Sym { SymKind kind; char *name; Type *t; V v; bool constant, remember, flows; int block; struct Sym *next; } Sym;
typedef struct NameList { const char *name; struct NameList *next; } NameList;
typedef struct {
    V fn; Type *ret; Sym *scope; int block; bool top, lines; Pos pos;
    BB brk, cont; NameList *bonded; BB at;
    struct Imagined *imagined, *outside;   // the innermost `imagine`, and the one around the current loop
} Ctx;
static Ctx cx;
static Sym *globals;
static int next_block = 1;
static V dn_line;

typedef struct Inst { Func *f; char *key; V fn; Type *ret; bool done; struct Inst *next; } Inst;
static Inst *insts;
static int inst_depth;
extern jmp_buf *trying;

static Ctx enter(V fn, Type *ret) {
    Ctx old = cx;
    old.at = LLVMGetInsertBlock(B);
    cx = (Ctx){.fn = fn, .ret = ret, .block = next_block++};
    LLVMAppendBasicBlockInContext(C, fn, "entry");
    BB b = LLVMAppendBasicBlockInContext(C, fn, "body");
    LLVMPositionBuilderAtEnd(B, b);
    return old;
}
static void leave(Ctx old) {
    BB e = LLVMGetEntryBasicBlock(cx.fn);
    LLVMPositionBuilderAtEnd(B, e);
    LLVMBuildBr(B, LLVMGetNextBasicBlock(e));
    cx = old;
    if (old.at) LLVMPositionBuilderAtEnd(B, old.at);
}
static BB block(const char *n) { return LLVMAppendBasicBlockInContext(C, cx.fn, n); }
static void at(BB b) { LLVMPositionBuilderAtEnd(B, b); }
static V alloca_(LT t) {
    BB cur = LLVMGetInsertBlock(B);
    LLVMPositionBuilderAtEnd(B, LLVMGetEntryBasicBlock(cx.fn));
    V a = LLVMBuildAlloca(B, t, "");
    LLVMSetAlignment(a, 16);
    LLVMPositionBuilderAtEnd(B, cur);
    return a;
}
static V ci(long v) { return LLVMConstInt(i64, (unsigned long long)v, true); }
static V ci32(long v) { return LLVMConstInt(i32, (unsigned long long)v, true); }
static V cb(bool v) { return LLVMConstInt(i1, v, false); }
static V cr(double v) { return LLVMConstReal(f64, v); }
static V cstr(const char *s) { return LLVMBuildGlobalStringPtr(B, s, "s"); }
static V num_const(long n, long d) { V f[2] = {ci(n), ci(d)}; return LLVMConstStructInContext(C, f, 2, false); }
static V pair(LT t, V a, V b) { return LLVMBuildInsertValue(B, LLVMBuildInsertValue(B, LLVMGetUndef(t), a, 0, ""), b, 1, ""); }
static V part(V v, unsigned i) { return LLVMBuildExtractValue(B, v, i, ""); }
static V int_num(V i) { return pair(tnum, i, ci(1)); }
static V load(LT t, V p) { return LLVMBuildLoad2(B, t, p, ""); }
static V offset(V p, long o) { V i = ci(o); return o ? LLVMBuildGEP2(B, i8, p, &i, 1, "") : p; }

static V call_rt(const char *name, int n, V *args) {
    V f = LLVMGetNamedFunction(M, name);
    if (!f) { fprintf(stderr, "denic: internal error: missing runtime function %s\n", name); exit(1); }
    LT ft = LLVMGlobalGetValueType(f);
    V x[16]; unsigned k = 0;
    for (int i = 0; i < n; i++) {   // two-field structs travel as two arguments
        LT t = LLVMTypeOf(args[i]);
        if (t == tnum || t == tvec2) { x[k++] = part(args[i], 0); x[k++] = part(args[i], 1); }
        else x[k++] = args[i];
    }
    V c = LLVMBuildCall2(B, ft, f, x, k, "");
    unsigned zx = LLVMGetEnumAttributeKindForName("zeroext", 7);
    for (unsigned i = 0; i < k; i++) if (LLVMTypeOf(x[i]) == i1) LLVMAddCallSiteAttribute(c, i + 1, LLVMCreateEnumAttribute(C, zx, 0));
    return c;
}
#define RT(name, ...) call_rt(name, (int)(sizeof((V[]){__VA_ARGS__}) / sizeof(V)), (V[]){__VA_ARGS__})
static V libm(const char *name, int n, V *a) {
    LT p[2] = {f64, f64};
    LT ft = LLVMFunctionType(f64, p, (unsigned)n, false);
    V f = LLVMGetNamedFunction(M, name);
    if (!f) f = LLVMAddFunction(M, name, ft);
    return LLVMBuildCall2(B, ft, f, a, (unsigned)n, "");
}
static void set_line(Pos p) { if (cx.lines) LLVMBuildStore(B, ci32(p.line), dn_line); }

static Sym *lookup(const char *n) {
    for (Sym *s = cx.scope; s; s = s->next) if (!strcmp(s->name, n)) return s;
    for (Sym *s = globals; s; s = s->next) if (!strcmp(s->name, n)) return s;
    return NULL;
}
static bool at_global(void) { return cx.top && cx.block == 0; }
static Sym *declare(char *name, Type *t, SymKind k, V v, bool constant, Pos p) {
    Sym **list = at_global() ? &globals : &cx.scope;
    for (Sym *s = *list; s; s = s->next) if (s->block == cx.block && !strcmp(s->name, name)) error_at(p, "%s is already defined in this block", name);
    if (t->k == K_NONE) error_at(p, "this has no value to put in %s", name);
    Sym *s = xalloc(sizeof *s);
    *s = (Sym){.kind = k, .name = name, .t = t, .v = v, .constant = constant, .block = cx.block, .next = *list};
    return *list = s;
}
static V zero(Type *t) {
    switch (t->k) {
        case K_MAP: case K_STRUCT: return LLVMConstNull(ptr);   // set up by storage() or dn_zero_ref
        case K_NUM: return num_const(0, 1);
        case K_TEXT: return cstr("");
        case K_LIST: case K_MAT: case K_ART: {   // a fresh empty list / 0x0 matrix or art
            V g = LLVMAddGlobal(M, tlist, "empty");
            LLVMSetInitializer(g, LLVMConstNull(tlist));
            return g;
        }
        default: return LLVMConstNull(t->ll);
    }
}
static V storage(Type *t, bool cell, const char *name) {
    LT lt = cell ? tcell : t->ll;
    if (!at_global()) return alloca_(lt);
    V g = LLVMAddGlobal(M, lt, name);
    LLVMSetLinkage(g, LLVMInternalLinkage);
    LLVMSetInitializer(g, cell ? LLVMConstNull(lt) : zero(t));
    LLVMSetAlignment(g, 16);
    if (!cell && (t->k == K_MAP || t->k == K_STRUCT)) {   // functions may read it before its line runs
        BB cur = LLVMGetInsertBlock(B);
        LLVMPositionBuilderAtEnd(B, LLVMGetEntryBasicBlock(cx.fn));
        LLVMBuildStore(B, RT("dn_zero_ref", cstr(t->desc)), g);
        LLVMPositionBuilderAtEnd(B, cur);
    }
    return g;
}

// ---------- conversions ----------
static bool is_scalar(Type *t) { return t->k == K_NUM || t->k == K_REAL; }
static bool can_coerce(Type *a, Type *b) {
    if ((b->k == K_COMPLEX && is_scalar(a)) || (b->k == K_COLOR && a->k == K_TEXT)) return true;
    if (a->k == K_LIST && b->k == K_LIST && b->elem->k == K_COMPLEX && is_scalar(a->elem)) return true;
    return a == b || (a->k == K_NUM && b->k == K_REAL) || (a->k == K_EMPTY && b->k == K_LIST) ||
        (a->k == K_LIST && b->k == K_LIST && a->elem->k == K_NUM && b->elem->k == K_REAL);
}
static V color_const(Color4 c) { int64_t h[2]; memcpy(h, &c, sizeof h); return num_const(h[0], h[1]); }
static V text_color(V text, Pos p) {   // "red" or "#ff8800"
    V s = LLVMIsAGlobalVariable(text) ? LLVMGetInitializer(text) : NULL;
    size_t n; Color4 c;
    if (!s || !LLVMIsConstantString(s)) return RT("dn_color", text);
    if (!color_named(LLVMGetAsString(s, &n), &c)) error_at(p, "I don't know the color \"%s\"; use a name like \"red\" or a code like \"#ff8800\"", LLVMGetAsString(s, &n));
    return color_const(c);
}
static V coerce(Val a, Type *t, Pos p) {
    if (a.t == t) return a.v;
    if (t->k == K_COLOR && a.t->k == K_TEXT) return text_color(a.v, p);
    if (t->k == K_COMPLEX && is_scalar(a.t)) return pair(tvec2, coerce(a, &REAL, p), cr(0));
    if (t->k == K_LIST && t->elem->k == K_COMPLEX && a.t->k == K_LIST && is_scalar(a.t->elem)) return RT("dn_list_complex", coerce(a, list_of(&REAL), p));
    if (a.t->k == K_NUM && t->k == K_REAL) {
        if (LLVMIsConstant(a.v)) {
            V n = LLVMGetAggregateElement(a.v, 0), d = LLVMGetAggregateElement(a.v, 1);
            if (n && d && LLVMIsAConstantInt(n) && LLVMIsAConstantInt(d)) return cr((double)LLVMConstIntGetSExtValue(n) / (double)LLVMConstIntGetSExtValue(d));
        }
        return RT("dn_num_real", a.v);
    }
    if (a.t->k == K_EMPTY && t->k == K_LIST) return a.v;
    if (can_coerce(a.t, t)) return RT("dn_list_real", a.v);
    if (a.t->k == K_REAL && t->k == K_NUM) error_at(p, "this is real (approximate) but num (exact) is needed here; use real for the variable, or round(...)");
    error_at(p, "expected %s here, but this is %s", t->name, a.t->name);
}
static Val gen(Expr *e, Type *want);
static Val value(Expr *e, Type *want) {
    Val v = gen(e, want);
    if (v.t->k == K_NONE) error_at(e->pos, "this doesn't produce a value");
    return v;
}
static V as(Expr *e, Type *t) { return coerce(value(e, t), t, e->pos); }
static bool is_fresh(Expr *e) {
    switch (e->kind) {
        case E_ID: case E_INDEX: case E_FIELD: case E_IF: case E_MATCH: return false;
        case E_CALL: return e->a->kind == E_ID;
        default: return true;
    }
}
// Lists, maps and structs have value semantics: storing one that already has an owner copies it.
static V copy_val(V v, Type *t) { return is_ref(t) ? RT("dn_copy", v, cstr(t->desc)) : v; }
static V own(V v, Type *t, Expr *e) { return is_fresh(e) ? v : copy_val(v, t); }
static V as_int(Expr *e) { V n = as(e, &NUM); return LLVMIsConstant(n) && LLVMConstIntGetSExtValue(LLVMGetAggregateElement(n, 1)) == 1 ? LLVMGetAggregateElement(n, 0) : RT("dn_num_int", n); }
static V slot_of(V v) { V s = alloca_(tnum); LLVMBuildStore(B, v, s); return s; }
static V to_text(Val v) {
    if (v.t->k == K_TEXT) return v.v;
    if (v.t->k == K_NUM) return RT("dn_num_text", v.v);
    if (v.t->k == K_REAL) return RT("dn_real_text", v.v);
    return RT("dn_text_of", slot_of(v.v), cstr(v.t->desc));
}
static void fail_if(V cond, const char *fn, V arg) {
    BB bad = block("bad"), ok = block("ok");
    LLVMBuildCondBr(B, cond, bad, ok);
    at(bad); RT(fn, arg); LLVMBuildUnreachable(B);
    at(ok);
}
static V read_sym(Sym *s) {
    if (s->kind == Y_VALUE) return s->v;
    if (s->kind == Y_CELL) {
        V k = load(i8, offset(s->v, 16));
        fail_if(LLVMBuildICmp(B, LLVMIntEQ, k, LLVMConstInt(i8, 0, false), ""), "dn_unknown", cstr(s->name));
    }
    return load(s->t->ll, s->v);
}

// ---------- operators ----------
static const char *op_name(int op) {
    static char b[2];
    const char *c[] = {"<", "<=", ">", ">=", "==", "!=", "and", "or"};
    if (op >= 256) return c[op - 256];
    b[0] = (char)op; return b;
}
static V fop(int op, V a, V b) {
    switch (op) {
        case OP_ADD: return LLVMBuildFAdd(B, a, b, "");
        case OP_SUB: return LLVMBuildFSub(B, a, b, "");
        case OP_MUL: return LLVMBuildFMul(B, a, b, "");
        case OP_DIV: return LLVMBuildFDiv(B, a, b, "");
        case OP_MOD: return RT("dn_fmod", a, b);
        default: return libm("pow", 2, (V[]){a, b});
    }
}
static Val arith(int op, Val a, Val b, Pos p) {
    Kind x = a.t->k, y = b.t->k;
    if ((x == K_COLOR || y == K_COLOR) && (x == K_TEXT || y == K_TEXT) && op == OP_ADD)
        error_at(p, "to add colors, write c + rgb(20, 20, 20); to put a color in a text, write \"{c}\"");
    if (x == K_COLOR || y == K_COLOR) {
        if ((op == OP_ADD || op == OP_SUB) && can_coerce(a.t, &COLOR) && can_coerce(b.t, &COLOR))
            return (Val){&COLOR, RT("dn_color_add", coerce(a, &COLOR, p), coerce(b, &COLOR, p), cr(op == OP_ADD ? 1 : -1))};
        if (x == K_COLOR && is_scalar(b.t) && (op == OP_MUL || op == OP_DIV)) {
            V k = coerce(b, &REAL, p);
            return (Val){&COLOR, RT("dn_color_scale", a.v, op == OP_MUL ? k : LLVMBuildFDiv(B, cr(1), k, ""))};
        }
        if (y == K_COLOR && is_scalar(a.t) && op == OP_MUL) return (Val){&COLOR, RT("dn_color_scale", b.v, coerce(a, &REAL, p))};
    } else if (x == K_TEXT || y == K_TEXT) {
        if (op == OP_ADD) return (Val){&TEXT, RT("dn_concat", to_text(a), to_text(b))};
    } else if ((x == K_COMPLEX || y == K_COMPLEX) && can_coerce(a.t, &COMPLEX) && can_coerce(b.t, &COMPLEX) && op != OP_MOD) {
        return (Val){&COMPLEX, RT("dn_c_op", coerce(a, &COMPLEX, p), coerce(b, &COMPLEX, p), ci32(op))};
    } else if (x == K_NUM && y == K_NUM) {
        const char *f = op == OP_ADD ? "dn_num_add" : op == OP_SUB ? "dn_num_sub" : op == OP_MUL ? "dn_num_mul" : op == OP_DIV ? "dn_num_div" : op == OP_MOD ? "dn_num_mod" : "dn_num_pow";
        return (Val){&NUM, RT(f, a.v, b.v)};
    } else if (is_scalar(a.t) && is_scalar(b.t)) {
        return (Val){&REAL, fop(op, coerce(a, &REAL, p), coerce(b, &REAL, p))};
    } else if (x == K_VEC2 && y == K_VEC2 && (op == OP_ADD || op == OP_SUB)) {
        return (Val){&VEC2, pair(tvec2, fop(op, part(a.v, 0), part(b.v, 0)), fop(op, part(a.v, 1), part(b.v, 1)))};
    } else if ((x == K_VEC2 && is_scalar(b.t) && (op == OP_MUL || op == OP_DIV)) || (is_scalar(a.t) && y == K_VEC2 && op == OP_MUL)) {
        if (y == K_VEC2) { Val t = a; a = b; b = t; }
        V k = coerce(b, &REAL, p);
        return (Val){&VEC2, pair(tvec2, fop(op, part(a.v, 0), k), fop(op, part(a.v, 1), k))};
    } else if (x == K_MAT && y == K_MAT) {
        if (op == OP_MUL) return (Val){&MAT, RT("dn_mat_mul", a.v, b.v)};
        if (op == OP_ADD || op == OP_SUB) return (Val){&MAT, RT("dn_mat_op", a.v, b.v, ci32(op))};
    } else if (x == K_MAT && y == K_LIST && is_scalar(b.t->elem) && op == OP_MUL) {
        return (Val){list_of(&REAL), RT("dn_mat_vec", a.v, coerce(b, list_of(&REAL), p))};
    } else if ((x == K_MAT && is_scalar(b.t) && (op == OP_MUL || op == OP_DIV)) || (is_scalar(a.t) && y == K_MAT && op == OP_MUL)) {
        if (y == K_MAT) { Val t = a; a = b; b = t; }
        return (Val){&MAT, RT("dn_mat_scale", a.v, coerce(b, &REAL, p), ci32(op))};
    } else if (x == K_LIST && y == K_LIST && is_scalar(a.t->elem) && is_scalar(b.t->elem) && (op == OP_ADD || op == OP_SUB)) {
        bool r = a.t->elem->k == K_REAL || b.t->elem->k == K_REAL;
        Type *t = list_of(r ? &REAL : &NUM);
        return (Val){t, RT("dn_vec_op", coerce(a, t, p), coerce(b, t, p), ci32(op), cb(r))};
    } else if ((x == K_LIST && is_scalar(a.t->elem) && is_scalar(b.t) && (op == OP_MUL || op == OP_DIV)) || (is_scalar(a.t) && y == K_LIST && is_scalar(b.t->elem) && op == OP_MUL)) {
        if (y == K_LIST) { Val t = a; a = b; b = t; }
        bool r = a.t->elem->k == K_REAL || b.t->k == K_REAL;
        Type *t = list_of(r ? &REAL : &NUM);
        return (Val){t, RT(r ? "dn_vec_scale_r" : "dn_vec_scale_n", coerce(a, t, p), coerce(b, r ? &REAL : &NUM, p), ci32(op))};
    }
    if (op == OP_MUL && x == y && (x == K_VEC2 || x == K_LIST)) error_at(p, "use dot(a, b) to multiply two vectors");
    error_at(p, "'%s' doesn't work between %s and %s", op_name(op), a.t->name, b.t->name);
}
static V compare(int op, Val a, Val b, Pos p) {
    static const LLVMIntPredicate ip[] = {LLVMIntSLT, LLVMIntSLE, LLVMIntSGT, LLVMIntSGE, LLVMIntEQ, LLVMIntNE};
    static const LLVMRealPredicate rp[] = {LLVMRealOLT, LLVMRealOLE, LLVMRealOGT, LLVMRealOGE, LLVMRealOEQ, LLVMRealUNE};
    int i = op - OP_LT;
    bool eq = op == OP_EQ || op == OP_NE;
    if (a.t->k == K_NUM && b.t->k == K_NUM) return LLVMBuildICmp(B, ip[i], RT("dn_num_cmp", a.v, b.v), ci32(0), "");
    if (is_scalar(a.t) && is_scalar(b.t)) return LLVMBuildFCmp(B, rp[i], coerce(a, &REAL, p), coerce(b, &REAL, p), "");
    if (a.t->k == K_TEXT && b.t->k == K_TEXT) return LLVMBuildICmp(B, ip[i], RT("dn_text_cmp", a.v, b.v), ci32(0), "");
    if (eq) {
        V r = NULL;
        if (a.t->k == K_BOOL && b.t->k == K_BOOL) return LLVMBuildICmp(B, ip[i], a.v, b.v, "");
        if ((a.t->k == K_COLOR && can_coerce(b.t, &COLOR)) || (b.t->k == K_COLOR && can_coerce(a.t, &COLOR))) r = RT("dn_color_eq", coerce(a, &COLOR, p), coerce(b, &COLOR, p));
        else
        if (a.t->k == b.t->k && a.t == b.t && (a.t->k == K_STRUCT || a.t->k == K_MAP || a.t->k == K_ART)) r = RT("dn_eq", a.v, b.v, cstr(a.t->desc));
        else if ((a.t->k == K_COMPLEX && can_coerce(b.t, &COMPLEX)) || (b.t->k == K_COMPLEX && can_coerce(a.t, &COMPLEX))) {
            V x = coerce(a, &COMPLEX, p), y = coerce(b, &COMPLEX, p);
            r = LLVMBuildAnd(B, LLVMBuildFCmp(B, LLVMRealOEQ, part(x, 0), part(y, 0), ""), LLVMBuildFCmp(B, LLVMRealOEQ, part(x, 1), part(y, 1), ""), "");
        } else if (a.t->k == K_VEC2 && b.t->k == K_VEC2)
            r = LLVMBuildAnd(B, LLVMBuildFCmp(B, LLVMRealOEQ, part(a.v, 0), part(b.v, 0), ""), LLVMBuildFCmp(B, LLVMRealOEQ, part(a.v, 1), part(b.v, 1), ""), "");
        else if ((a.t->k == K_LIST || a.t->k == K_EMPTY) && (b.t->k == K_LIST || b.t->k == K_EMPTY)) {
            Type *t = can_coerce(a.t, b.t) ? b.t : a.t;
            if (can_coerce(a.t, b.t) || can_coerce(b.t, a.t)) r = RT("dn_list_eq", coerce(a, t, p), coerce(b, t, p), cstr(t->desc + 1));
        }
        if (r) return op == OP_EQ ? r : LLVMBuildNot(B, r, "");
    }
    error_at(p, "'%s' can't compare %s with %s", op_name(op), a.t->name, b.t->name);
}
// Equality with rounding tolerance, used to verify bonds.
static V close_to(Val a, Val b, Pos p) {
    if (is_scalar(a.t) && is_scalar(b.t) && (a.t->k == K_REAL || b.t->k == K_REAL)) return RT("dn_close", coerce(a, &REAL, p), coerce(b, &REAL, p));
    if ((a.t->k == K_VEC2 && b.t->k == K_VEC2) || (a.t->k == K_COMPLEX && b.t->k == K_COMPLEX)) return LLVMBuildAnd(B, RT("dn_close", part(a.v, 0), part(b.v, 0)), RT("dn_close", part(a.v, 1), part(b.v, 1)), "");
    if ((a.t->k == K_COLOR && can_coerce(b.t, &COLOR)) || (b.t->k == K_COLOR && can_coerce(a.t, &COLOR))) return RT("dn_color_close", coerce(a, &COLOR, p), coerce(b, &COLOR, p));
    return compare(OP_EQ, a, b, p);
}

// ---------- expressions ----------
static Val gen_call(Expr *e, Type *want);
static Val gen_num(Expr *e) {
    // small literals become constants, huge ones are parsed at run time
    __int128 n = 0; long d = 1, scale = 0; int digits = 0; bool dot = false;
    const char *s = e->s;
    for (; *s && *s != 'e' && *s != 'E'; s++) {
        if (*s == '.') { dot = true; continue; }
        if (n || *s != '0') digits++;
        if (digits > 18) goto big;
        n = n * 10 + (*s - '0');
        if (dot) scale--;
    }
    if (*s) scale += strtol(s + 1, NULL, 10);
    if (!n) return (Val){&NUM, num_const(0, 1)};
    for (; scale > 0; scale--) { n *= 10; if (n > INT64_MAX) goto big; }
    if (scale < -18) goto big;
    for (; scale < 0; scale++) d *= 10;
    long a = (long)n, b = d;
    while (b) { long t = a % b; a = b; b = t; }
    return (Val){&NUM, num_const((long)n / a, d / a)};
big:
    return (Val){&NUM, RT("dn_num_parse", cstr(e->s))};
}
static Val gen_if(Expr *e, Type *want) {
    V c = as(e->a, &BOOL);
    BB yes = block("then"), no = block("else"), end = block("end");
    LLVMBuildCondBr(B, c, yes, no);
    at(yes); Val a = value(e->b, want); yes = LLVMGetInsertBlock(B);
    at(no); Val b = value(e->c, want); no = LLVMGetInsertBlock(B);
    Type *t = can_coerce(a.t, b.t) ? b.t : a.t;
    if (want && want->k == K_COLOR && t->k == K_TEXT) t = want;      // the names are checked now, not when they are used
    if (!can_coerce(a.t, t) || !can_coerce(b.t, t)) error_at(e->pos, "both sides of this if must have the same type, but they are %s and %s", a.t->name, b.t->name);
    at(yes); V va = coerce(a, t, e->pos); yes = LLVMGetInsertBlock(B); LLVMBuildBr(B, end);
    at(no); V vb = coerce(b, t, e->pos); no = LLVMGetInsertBlock(B); LLVMBuildBr(B, end);
    at(end);
    V phi = LLVMBuildPhi(B, t->ll, "");
    LLVMAddIncoming(phi, (V[]){va, vb}, (BB[]){yes, no}, 2);
    return (Val){t, phi};
}
static Val gen_list(Expr *e, Type *want) {
    Type *ew = want && want->k == K_LIST ? want->elem : NULL;
    if (!e->n) return (Val){want && want->k == K_LIST ? want : &EMPTY, RT("dn_list", ci(0), cstr("n"))};
    Val *v = xalloc(sizeof(Val) * (size_t)e->n);
    Type *t = ew;
    for (int i = 0; i < e->n; i++) {
        v[i] = value(e->args[i], ew);
        if (!t || (!can_coerce(v[i].t, t) && can_coerce(t, v[i].t))) t = v[i].t;
    }
    if (t->k == K_EMPTY) error_at(e->pos, "I can't tell what goes in these empty lists; give the variable a type, for example: var a: [[num]] = ...");
    V l = RT("dn_list", ci(e->n), cstr(t->desc)), data = load(ptr, offset(l, 16));
    for (int i = 0; i < e->n; i++)
        LLVMBuildStore(B, own(coerce(v[i], t, e->args[i]->pos), t, e->args[i]), offset(data, (long)i * stride(t)));
    return (Val){list_of(t), l};
}
static Sym *cell_of(Expr *e, const char *what) {
    Sym *s = e->kind == E_ID ? lookup(e->s) : NULL;
    if (!s || !s->remember) error_at(e->pos, "%s only works on variables declared with 'remember var'", what);
    return s;
}
static Val gen_before(Expr *var, V n) {
    Sym *s = cell_of(var, "before");
    return (Val){s->t, load(s->t->ll, RT("dn_before", s->v, n))};
}
static int field_index(Type *t, const char *f, Pos p) {
    if (t->def->is_enum) error_at(p, "%s is an enum: use match to look inside it", t->name);
    VariantDef *v = &t->def->v[0];
    for (int i = 0; i < v->n; i++) if (!strcmp(v->fields[i], f)) return i;
    error_at(p, "%s has no field called '%s'", t->name, f);
}
static bool bonded_struct(Type *t) { return t->k == K_STRUCT && t->def->bonds; }
static VariantDef *find_variant(const char *n, Type **t, int *index) {
    for (TypeDef *d = prog->types; d; d = d->next)
        for (int i = 0; i < d->n; i++) if (!strcmp(d->v[i].name, n)) { *t = d->cg; *index = i; return &d->v[i]; }
    return NULL;
}
static Val construct(VariantDef *d, Type *t, int index, Expr *e) {   // e is the call, or NULL if there are no fields
    int n = e ? e->n : 0;
    bool named = false;
    V *v = xalloc(sizeof(V) * (size_t)(d->n + 1));
    for (int i = 0; i < n; i++) {
        int k = i;
        if (e->names && e->names[i]) {
            named = true;
            for (k = 0; k < d->n && strcmp(d->fields[k], e->names[i]); k++) ;
            if (k == d->n) error_at(e->args[i]->pos, "%s has no field called '%s'", d->name, e->names[i]);
        } else if (named) error_at(e->args[i]->pos, "values without a name must come first");
        if (k >= d->n) error_at(e->pos, "%s has %d field%s, but got %d values", d->name, d->n, d->n == 1 ? "" : "s", n);
        if (v[k]) error_at(e->args[i]->pos, "%s is given twice", d->fields[k]);
        Type *ft = resolve(d->types[k], false);
        v[k] = own(as(e->args[i], ft), ft, e->args[i]);
    }
    bool bonded = bonded_struct(t);     // fields left out are worked out from the bonds
    if (!named && n != d->n && !(bonded && n < d->n)) error_at(e ? e->pos : d->pos, "%s has %d field%s, but got %d value%s", d->name, d->n, d->n == 1 ? "" : "s", n, n == 1 ? "" : "s");
    V p = RT("dn_struct", ci32(d->n));
    LLVMBuildStore(B, num_const(index, 1), p);
    for (int i = 0; i < d->n; i++) {
        V at_ = offset(p, 16L * (i + 1));
        if (v[i]) LLVMBuildStore(B, v[i], at_); else RT("dn_zero", at_, cstr(resolve(d->types[i], false)->desc));
    }
    if (bonded) {
        long given = 0;
        for (int i = 0; i < d->n; i++) if (v[i]) given |= 1l << i;
        RT("dn_struct_made", p, cstr(t->desc), ci(given));
    }
    return (Val){t, p};
}
static Val gen_map_literal(Expr *e, Type *want) {
    Type *kt = want && want->k == K_MAP ? want->key : NULL, *vt = want && want->k == K_MAP ? want->elem : NULL;
    if (!e->n && !kt) error_at(e->pos, "I can't tell what goes in this empty map; write for example: var m: {text: num} = {}");
    Val *v = xalloc(sizeof(Val) * (size_t)(e->n + 1));
    for (int i = 0; i < e->n; i++) {
        Type **t = i % 2 ? &vt : &kt;
        v[i] = value(e->args[i], *t);
        if (!*t || (!can_coerce(v[i].t, *t) && can_coerce(*t, v[i].t))) *t = v[i].t;
    }
    if (kt->k != K_NUM && kt->k != K_TEXT) error_at(e->args[0]->pos, "map keys must be num or text, not %s", kt->name);
    if (vt->k == K_EMPTY) error_at(e->pos, "I can't tell what goes in these empty lists; give the variable a type");
    Type *t = map_of(kt, vt);
    V m = RT("dn_map", cstr(t->desc));
    for (int i = 0; i < e->n; i += 2) {
        V k = slot_of(coerce(v[i], kt, e->args[i]->pos)), x = own(coerce(v[i + 1], vt, e->args[i + 1]->pos), vt, e->args[i + 1]);
        LLVMBuildStore(B, x, RT("dn_map_put", m, k, cstr(t->desc)));
    }
    return (Val){t, m};
}
static void gen_block(Stmt *b);
// match, as an expression (values) or as a statement (bodies)
static Val gen_match(Expr *subject, Arm *arms, int n, Expr **values, Stmt **bodies, Type *want, Pos pos) {
    Val s = value(subject, NULL);
    bool en = s.t->k == K_STRUCT, done = false;
    if (en && !s.t->def->is_enum) error_at(subject->pos, "%s is a struct; match works on enums, numbers and text", s.t->name);
    bool *seen = en ? xalloc((size_t)s.t->def->n) : NULL;
    if (!n) error_at(pos, "this match has no cases");
    BB end = block("matchend"), *from = xalloc(sizeof(BB) * (size_t)n);
    Val *v = xalloc(sizeof(Val) * (size_t)n);
    Type *t = NULL;
    for (int i = 0; i < n; i++) {
        Arm *a = &arms[i];
        if (done) error_at(a->pos, "'else' must be the last case");
        BB next = NULL;
        Sym *scope = cx.scope; int old = cx.block;
        VariantDef *d = NULL;
        if (!a->named) done = true;
        else {
            V test;
            BB body = block("case"); next = block("next");
            if (a->variant) {
                if (!en) error_at(a->pos, "'%s' isn't a value; this match is on %s", a->variant, s.t->name);
                int k = 0;
                while (k < s.t->def->n && strcmp(s.t->def->v[k].name, a->variant)) k++;
                if (k == s.t->def->n) error_at(a->pos, "%s has no variant called '%s'", s.t->name, a->variant);
                if (seen[k]) error_at(a->pos, "%s is handled twice", a->variant);
                seen[k] = true;
                d = &s.t->def->v[k];
                if (a->nbinds && a->nbinds != d->n) error_at(a->pos, "%s has %d field%s, but this names %d", d->name, d->n, d->n == 1 ? "" : "s", a->nbinds);
                test = LLVMBuildICmp(B, LLVMIntEQ, load(i64, s.v), ci(k), "");
            } else test = compare(OP_EQ, s, value(a->lit, NULL), a->pos);
            LLVMBuildCondBr(B, test, body, next);
            at(body);
        }
        cx.block = next_block++;
        for (int k = 0; k < a->nbinds; k++) {
            Type *ft = resolve(d->types[k], false);
            if (strcmp(a->binds[k], "_")) declare(a->binds[k], ft, Y_VALUE, load(ft->ll, offset(s.v, 16L * (k + 1))), true, a->pos);
        }
        if (values) {
            v[i] = value(values[i], want ? want : t);
            if (!t || (!can_coerce(v[i].t, t) && can_coerce(t, v[i].t))) t = v[i].t;
            else if (!can_coerce(v[i].t, t)) error_at(values[i]->pos, "every case must give the same type, but this is %s and an earlier one is %s", v[i].t->name, t->name);
            from[i] = LLVMGetInsertBlock(B);
        } else { gen_block(bodies[i]); LLVMBuildBr(B, end); }
        cx.scope = scope; cx.block = old;
        if (next) at(next);
    }
    if (!done) {
        if (en) for (int k = 0; k < s.t->def->n; k++) if (!seen[k]) error_at(pos, "this match doesn't handle %s; add it, or add an 'else' case", s.t->def->v[k].name);
        if (en) LLVMBuildUnreachable(B);
        else if (values) error_at(pos, "add an 'else' case, so there is always a value");
        else LLVMBuildBr(B, end);
    }
    if (!values) { at(end); return (Val){&NONE, NULL}; }
    V *in = xalloc(sizeof(V) * (size_t)n);
    for (int i = 0; i < n; i++) { at(from[i]); in[i] = coerce(v[i], t, values[i]->pos); from[i] = LLVMGetInsertBlock(B); LLVMBuildBr(B, end); }
    at(end);
    V phi = LLVMBuildPhi(B, t->ll, "");
    LLVMAddIncoming(phi, in, from, (unsigned)n);
    return (Val){t, phi};
}
static Val gen_field(Expr *e) {
    const char *f = e->s;
    if (!strcmp(f, "before")) return gen_before(e->a, ci(1));
    if (!strcmp(f, "changes")) return (Val){&NUM, int_num(RT("dn_changes", cell_of(e->a, f)->v))};
    if (!strcmp(f, "history")) { Sym *s = cell_of(e->a, f); return (Val){list_of(s->t), RT("dn_history", s->v, cstr(s->t->desc))}; }
    Val a = value(e->a, NULL);
    if (a.t->k == K_STRUCT) {
        int i = field_index(a.t, f, e->pos);
        Type *t = resolve(a.t->def->v[0].types[i], false);
        if (bonded_struct(a.t)) RT("dn_field_check", a.v, ci32(i), cstr(f));
        return (Val){t, load(t->ll, offset(a.v, 16L * (i + 1)))};
    }
    if (a.t->k == K_MAP && !strcmp(f, "len")) return (Val){&NUM, int_num(load(i64, a.v))};
    if (a.t->k == K_VEC2 && !strcmp(f, "x")) return (Val){&REAL, part(a.v, 0)};
    if (a.t->k == K_VEC2 && !strcmp(f, "y")) return (Val){&REAL, part(a.v, 1)};
    if (a.t->k == K_ART && (!strcmp(f, "width") || !strcmp(f, "height"))) return (Val){&NUM, int_num(load(i64, offset(a.v, *f == 'h' ? 8 : 0)))};
    if (a.t->k == K_COLOR && strlen(f) == 1 && strchr("rgba", *f)) return (Val){&REAL, RT("dn_color_part", a.v, ci32(strchr("rgba", *f) - "rgba"))};
    if ((a.t->k == K_LIST || a.t->k == K_EMPTY) && !strcmp(f, "len")) return (Val){&NUM, int_num(load(i64, a.v))};
    if (a.t->k == K_TEXT && !strcmp(f, "len")) return (Val){&NUM, int_num(RT("dn_text_len", a.v))};
    if (a.t->k == K_MAT && !strcmp(f, "rows")) return (Val){&NUM, int_num(load(i64, a.v))};
    if (a.t->k == K_MAT && !strcmp(f, "cols")) return (Val){&NUM, int_num(load(i64, offset(a.v, 8)))};
    error_at(e->pos, "%s has no '.%s'", a.t->name, f);
}
static Val gen(Expr *e, Type *want) {
    switch (e->kind) {
        case E_NUM: return gen_num(e);
        case E_TEXT: return (Val){&TEXT, cstr(e->s)};
        case E_BOOL: return (Val){&BOOL, cb(e->op)};
        case E_ID: {
            Sym *s = lookup(e->s);
            if (e->primes) error_at(e->pos, "write %s' with an argument, for example %s'(2)", e->s, e->s);
            if (s) return (Val){s->t, read_sym(s)};
            { Type *t; int k; VariantDef *d = find_variant(e->s, &t, &k); if (d) { if (d->n) error_at(e->pos, "%s has fields: write %s(...)", e->s, e->s); return construct(d, t, k, NULL); } }
            if (!strcmp(e->s, "i")) return (Val){&COMPLEX, LLVMConstStructInContext(C, (V[]){cr(0), cr(1)}, 2, false)};
            if (!strcmp(e->s, "pi")) return (Val){&REAL, cr(M_PI)};
            if (!strcmp(e->s, "tau")) return (Val){&REAL, cr(2 * M_PI)};
            if (!strcmp(e->s, "e")) return (Val){&REAL, cr(M_E)};
            if (!strcmp(e->s, "none")) return (Val){&COLOR, num_const(0, 0)};
            if (find_func(e->s)) error_at(e->pos, "%s is a function: call it with %s(...)", e->s, e->s);
            error_at(e->pos, "I don't know '%s'; declare it with var or let", e->s);
        }
        case E_BIN: {
            if (e->op == OP_AND || e->op == OP_OR) {
                V a = as(e->a, &BOOL);
                BB from = LLVMGetInsertBlock(B), rhs = block("rhs"), end = block("end");
                if (e->op == OP_AND) LLVMBuildCondBr(B, a, rhs, end); else LLVMBuildCondBr(B, a, end, rhs);
                at(rhs); V b = as(e->b, &BOOL); BB from2 = LLVMGetInsertBlock(B); LLVMBuildBr(B, end);
                at(end);
                V phi = LLVMBuildPhi(B, i1, "");
                LLVMAddIncoming(phi, (V[]){a, b}, (BB[]){from, from2}, 2);
                return (Val){&BOOL, phi};
            }
            bool cmp = e->op >= OP_LT;
            Val a = value(e->a, cmp ? NULL : want), b = value(e->b, cmp ? a.t : want);
            if (cmp) return (Val){&BOOL, compare(e->op, a, b, e->pos)};
            return arith(e->op, a, b, e->pos);
        }
        case E_CHAIN: {
            Val prev = value(e->args[0], NULL); V r = NULL;
            for (int i = 1; i < e->n; i++) {
                Val next = value(e->args[i], NULL);
                V c = compare(e->ops[i - 1], prev, next, e->args[i]->pos);
                r = r ? LLVMBuildAnd(B, r, c, "") : c;
                prev = next;
            }
            return (Val){&BOOL, r};
        }
        case E_NEG: {
            Val a = value(e->a, want);
            if (a.t->k == K_REAL) return (Val){&REAL, LLVMBuildFNeg(B, a.v, "")};
            if (a.t->k == K_COMPLEX) return (Val){&COMPLEX, pair(tvec2, LLVMBuildFNeg(B, part(a.v, 0), ""), LLVMBuildFNeg(B, part(a.v, 1), ""))};
            if (a.t->k == K_NUM) {
                V n = LLVMIsConstant(a.v) ? LLVMGetAggregateElement(a.v, 0) : NULL;
                if (n) return (Val){&NUM, num_const(-LLVMConstIntGetSExtValue(n), LLVMConstIntGetSExtValue(LLVMGetAggregateElement(a.v, 1)))};
                return (Val){&NUM, RT("dn_num_sub", num_const(0, 1), a.v)};
            }
            return arith(OP_MUL, a, (Val){&NUM, num_const(-1, 1)}, e->pos);
        }
        case E_NOT: return (Val){&BOOL, LLVMBuildNot(B, as(e->a, &BOOL), "")};
        case E_FACT: return (Val){&NUM, RT("dn_num_fact", as(e->a, &NUM))};
        case E_IF: return gen_if(e, want);
        case E_LIST: return gen_list(e, want);
        case E_MAP: return gen_map_literal(e, want);
        case E_MATCH: return gen_match(e->a, e->arms, e->n, e->args, NULL, want, e->pos);
        case E_LAMBDA: error_at(e->pos, "a function like this can only be given to map, filter, reduce and similar");
        case E_RANGE: {
            V a = as_int(e->a), b = as_int(e->b);
            return (Val){list_of(&NUM), RT("dn_range", a, e->op ? LLVMBuildSub(B, b, ci(1), "") : b)};
        }
        case E_INTERP: {
            V s = NULL;
            for (int i = 0; i < e->n; i++) { V x = to_text(value(e->args[i], NULL)); s = s ? RT("dn_concat", s, x) : x; }
            return (Val){&TEXT, s};
        }
        case E_INDEX: {
            Val a = value(e->a, NULL);
            if (a.t->k == K_MAT) {
                if (!e->c) error_at(e->pos, "a matrix needs two indexes: m[row, column]");
                V r = as_int(e->b), c = as_int(e->c);
                return (Val){&REAL, RT("dn_mat_at", a.v, r, c)};
            }
            if (a.t->k == K_ART) {
                if (!e->c) error_at(e->pos, "a pixel needs two numbers: art[x, y]");
                V px = as_int(e->b), py = as_int(e->c);
                return (Val){&COLOR, RT("dn_art_at", a.v, px, py)};
            }
            if (a.t->k == K_MAP && !e->c) return (Val){a.t->elem, load(a.t->elem->ll, RT("dn_map_at", a.v, slot_of(as(e->b, a.t->key)), cstr(a.t->desc)))};
            if (a.t->k == K_TEXT && !e->c) { V k = as_int(e->b); return (Val){&TEXT, RT("dn_text_slice", a.v, k, LLVMBuildAdd(B, k, ci(1), ""))}; }
            if (a.t->k != K_LIST || e->c) error_at(e->pos, "%s can't be indexed like this", a.t->name);
            return (Val){a.t->elem, load(a.t->elem->ll, RT("dn_list_at", a.v, as_int(e->b), ci(stride(a.t->elem))))};
        }
        case E_FIELD: return gen_field(e);
        case E_CALL: return gen_call(e, want);
    }
    return (Val){&NONE, NULL};
}

// ---------- changing variables ----------
typedef struct { V addr, temp; Type *t; Sym *root; struct { V s; Type *t; int field; } in[16]; int nin; } Place;   // in: structs with bonds on the way
static Sym *root_of(Expr *e) {
    Expr *r = e;
    while (r->kind == E_INDEX || r->kind == E_FIELD) r = r->a;
    if (r->kind != E_ID) error_at(e->pos, "this can't be changed; only variables can");
    Sym *s = lookup(r->s);
    if (!s) error_at(r->pos, "I don't know '%s'; create it first with: var %s = ...", r->s, r->s);
    if (s->constant) error_at(r->pos, "%s can't be changed; only variables declared with var can", r->s);
    return s;
}
static V address(Expr *e, V root, Sym *s, Type **t, Place *p) {
    if (e->kind == E_ID) { *t = s->t; return root; }
    V a = address(e->a, root, s, t, p);
    if (e->kind == E_FIELD) {
        if ((*t)->k == K_STRUCT) {
            int i = field_index(*t, e->s, e->pos);
            V at_ = load(ptr, a);
            if (bonded_struct(*t)) {
                if (p->nin == 16) error_at(e->pos, "this is nested too deeply");
                p->in[p->nin].s = at_; p->in[p->nin].t = *t; p->in[p->nin++].field = i;
            }
            *t = resolve((*t)->def->v[0].types[i], false);
            return offset(at_, 16L * (i + 1));
        }
        if ((*t)->k == K_VEC2 && (!strcmp(e->s, "x") || !strcmp(e->s, "y"))) { *t = &REAL; return offset(a, e->s[0] == 'y' ? 8 : 0); }
        error_at(e->pos, ".%s of %s can't be changed", e->s, (*t)->name);
    }
    if ((*t)->k == K_MAP && !e->c) {
        Type *m = *t;
        *t = m->elem;
        V k = slot_of(as(e->b, m->key));
        return RT("dn_map_put", load(ptr, a), k, cstr(m->desc));
    }
    if ((*t)->k != K_LIST || e->c) error_at(e->pos, "items of %s can't be changed", (*t)->name);
    *t = (*t)->elem;
    return RT("dn_list_at", load(ptr, a), as_int(e->b), ci(stride(*t)));
}
static Place open_place(Expr *e, bool overwrite) {
    Place p = {.root = root_of(e)};
    if (p.root->kind == Y_CELL) {   // work on a copy, then assign it as a whole
        p.temp = alloca_(tnum);
        if (e->kind != E_ID || !overwrite) LLVMBuildStore(B, copy_val(read_sym(p.root), p.root->t), p.temp);
        p.addr = address(e, p.temp, p.root, &p.t, &p);
    } else p.addr = address(e, p.root->v, p.root, &p.t, &p);
    return p;
}
static void close_place(Place p, V keep, int nkeep, long fields) {   // fields: which fields of the innermost struct stay the same
    for (int i = p.nin; i-- > 0; fields = 0) RT("dn_struct_set", p.in[i].s, cstr(p.in[i].t->desc), ci32(p.in[i].field), ci(fields));
    if (p.temp) RT("dn_cell_set", p.root->v, p.temp, keep ? keep : LLVMConstNull(ptr), ci32(nkeep));
}

// ---------- calls ----------
static V user_fn(Func *f) { return ((Inst *)f->cg)->fn; }
static void need(Expr *e, int n, const char *usage) { if (e->n != n) error_at(e->pos, "usage: %s", usage); }

static Inst *instance(Func *f, Type **types, int n, Pos p) {
    char *key = fmt_str("%s", f->name);
    for (int i = 0; i < n; i++) key = fmt_str("%s,%s", key, types[i]->name);
    for (Inst *i = insts; i; i = i->next) if (i->f == f && !strcmp(i->key, key)) return i;

    if (++inst_depth > 100) error_at(p, "%s keeps needing new versions of itself; write it with fn instead", f->name);
    Inst *in = xalloc(sizeof *in);
    *in = (Inst){.f = f, .key = key, .next = insts};
    insts = in;
    bool real = false;
    LT *pt = xalloc(sizeof(LT) * (size_t)n);
    for (int i = 0; i < n; i++) { pt[i] = types[i]->ll; real |= types[i]->k == K_REAL; }
    Type *guess = real ? &REAL : &NUM;     // only matters if the function calls itself
    for (int round = 0;; round++) {
        in->ret = guess;
        in->fn = LLVMAddFunction(M, fmt_str("m_%s", f->name), LLVMFunctionType(guess->ll, pt, (unsigned)n, false));
        Ctx old = enter(in->fn, guess);
        for (int i = 0; i < n; i++) declare(f->params[i], types[i], Y_VALUE, LLVMGetParam(in->fn, (unsigned)i), true, f->pos);
        Val v = value(f->expr, NULL);
        bool ok = v.t == guess;
        if (ok) LLVMBuildRet(B, own(v.v, v.t, f->expr)); else LLVMBuildUnreachable(B);
        leave(old);
        if (ok) break;
        LLVMReplaceAllUsesWith(in->fn, LLVMGetUndef(ptr));
        LLVMDeleteFunction(in->fn);
        if (round) error_at(f->pos, "I can't work out the result type of %s; write it with fn instead", f->name);
        guess = v.t;
    }
    in->done = true;
    inst_depth--;
    return in;
}
static Val call_user(Func *f, Val *a, Expr *e) {
    if (f->n != e->n) error_at(e->pos, "%s takes %d value%s, but got %d", f->name, f->n, f->n == 1 ? "" : "s", e->n);
    V *v = xalloc(sizeof(V) * (size_t)(e->n + 1));
    Inst *in;
    if (f->kind == F_MATH) {
        Type **t = xalloc(sizeof(Type *) * (size_t)(e->n + 1));
        for (int i = 0; i < e->n; i++) { t[i] = a[i].t; v[i] = a[i].v; }
        in = instance(f, t, e->n, e->pos);
    } else {
        in = f->cg;
        for (int i = 0; i < e->n; i++) {
            Type *t = resolve(f->ptypes[i], f->kind == F_EXTERN);
            if (t->k == K_CINT) v[i] = LLVMBuildTrunc(B, RT("dn_num_int", coerce(a[i], &NUM, e->args[i]->pos)), i32, "");
            else if (t->k == K_CFLOAT) v[i] = LLVMBuildFPTrunc(B, coerce(a[i], &REAL, e->args[i]->pos), LLVMFloatTypeInContext(C), "");
            else v[i] = coerce(a[i], t, e->args[i]->pos);
        }
    }
    V r = LLVMBuildCall2(B, LLVMGlobalGetValueType(in->fn), in->fn, v, (unsigned)e->n, "");
    if (f->kind == F_FN) set_line(e->pos);
    if (in->ret->k == K_CINT) return (Val){&NUM, int_num(LLVMBuildSExt(B, r, i64, ""))};
    if (in->ret->k == K_CFLOAT) return (Val){&REAL, LLVMBuildFPExt(B, r, f64, "")};
    return (Val){in->ret, r};
}
static Val call_args(Func *f, Expr *e) {
    for (int i = 0; i < e->nnames; i++) if (e->names[i]) error_at(e->args[i]->pos, "only structs and enums take values by name");
    Val *a = xalloc(sizeof(Val) * (size_t)(e->n + 1));
    for (int i = 0; i < e->n; i++) a[i] = value(e->args[i], f->ptypes && i < f->n ? resolve(f->ptypes[i], f->kind == F_EXTERN) : NULL);
    return call_user(f, a, e);
}
static Func *func_arg(Expr *e) {
    Func *f = e->kind == E_ID && !lookup(e->s) ? find_func(e->s) : NULL;
    if (!f) error_at(e->pos, "expected the name of a function here, for example f, after defining f(x) = x^2");
    return e->primes ? derivative_of(f, e->primes, e->pos) : f;
}
// A plain double -> double function around f, for the calculus routines.
static V real_function(Expr *e) {
    if (e->kind == E_LAMBDA) {
        if (e->nnames != 1) error_at(e->pos, "this needs a function of one variable");
        V w = LLVMAddFunction(M, "wrap", LLVMFunctionType(f64, &f64, 1, false));
        Ctx old = enter(w, &REAL);
        declare(e->names[0], &REAL, Y_VALUE, LLVMGetParam(w, 0), true, e->pos);
        LLVMBuildRet(B, as(e->a, &REAL));
        leave(old);
        return w;
    }
    Func *f = func_arg(e);
    V w = LLVMAddFunction(M, "wrap", LLVMFunctionType(f64, &f64, 1, false));
    Ctx old = enter(w, &REAL);
    Val a = {&REAL, LLVMGetParam(w, 0)};
    Expr c = {.kind = E_CALL, .pos = e->pos, .n = 1, .args = &e};
    LLVMBuildRet(B, coerce(call_user(f, &a, &c), &REAL, e->pos));
    leave(old);
    return w;
}
static bool is_func(Expr *e) { return e->kind == E_LAMBDA || (e->kind == E_ID && !lookup(e->s) && find_func(e->s)); }
// Calls a function argument. Lambdas are expanded in place, so they can use surrounding variables.
static Val apply(Expr *fe, Val *a, int n, Pos pos) {
    Val r;
    if (fe->kind == E_LAMBDA) {
        if (fe->nnames != n) error_at(fe->pos, "this function needs %d parameter%s here", n, n == 1 ? "" : "s");
        Sym *scope = cx.scope; int old = cx.block;
        bool top = cx.top;
        cx.block = next_block++;
        for (int i = 0; i < n; i++) declare(fe->names[i], a[i].t, Y_VALUE, a[i].v, true, fe->pos);
        r = value(fe->a, NULL);
        r.v = own(r.v, r.t, fe->a);
        cx.scope = scope; cx.block = old; cx.top = top;
        return r;
    }
    Expr **args = xalloc(sizeof(Expr *) * (size_t)n);
    for (int i = 0; i < n; i++) args[i] = fe;
    Expr c = {.kind = E_CALL, .pos = pos, .n = n, .args = args};
    r = call_user(func_arg(fe), a, &c);
    if (r.t->k == K_NONE) error_at(fe->pos, "this function doesn't return a value");
    return r;
}
// A loop over 0..n-1. Code that must run before it can still be added at l.pre until loop_end.
typedef struct { V n, addr, i; BB pre, loop, end; } Loop;
static Loop loop_begin(V n) {
    Loop l = {.n = n, .addr = alloca_(i64), .pre = LLVMGetInsertBlock(B), .loop = block("each"), .end = block("eachend")};
    BB body = block("eachbody");
    at(l.loop);
    l.i = load(i64, l.addr);
    LLVMBuildCondBr(B, LLVMBuildICmp(B, LLVMIntSLT, l.i, n, ""), body, l.end);
    at(body);
    return l;
}
static void loop_end(Loop l) {
    LLVMBuildStore(B, LLVMBuildAdd(B, l.i, ci(1), ""), l.addr);
    LLVMBuildBr(B, l.loop);
    at(l.pre);
    LLVMBuildStore(B, ci(0), l.addr);
    LLVMBuildBr(B, l.loop);
    at(l.end);
}
static V item_at(V data, V i, Type *t) { V o = LLVMBuildMul(B, i, ci(stride(t)), ""); return LLVMBuildGEP2(B, i8, data, &o, 1, ""); }
static Val as_list(Expr *e, const char *f) {
    Val l = value(e, NULL);
    if (l.t->k != K_LIST) error_at(e->pos, "%s needs a list, but this is %s", f, l.t->name);
    return l;
}
static Val map_list(Expr *fe, Val l, Pos pos) {
    V src = load(ptr, offset(l.v, 16));
    Loop lp = loop_begin(load(i64, l.v));
    Val x = {l.t->elem, load(l.t->elem->ll, item_at(src, lp.i, l.t->elem))}, r = apply(fe, &x, 1, pos);
    BB cur = LLVMGetInsertBlock(B);
    at(lp.pre);
    V out = RT("dn_list", lp.n, cstr(r.t->desc)), dst = load(ptr, offset(out, 16));
    at(cur);
    LLVMBuildStore(B, r.v, item_at(dst, lp.i, r.t));
    loop_end(lp);
    return (Val){list_of(r.t), out};
}
// Painting with a variable that the art is bonded to keeps the link to it.
static V ink_for(Expr *art, Expr *color) {
    Sym *a = art->kind == E_ID ? lookup(art->s) : NULL, *c = color->kind == E_ID ? lookup(color->s) : NULL;
    return a && c && a->kind == Y_CELL && c->kind == Y_CELL ? RT("dn_ink", a->v, c->v) : ci32(0);
}
// The larger built-ins: lists, maps, text, complex numbers, files, plots.
static bool gen_builtin2(Expr *e, Type *want, Val *out) {
    const char *f = e->a->s;
    Expr **x = e->args;
    #define IS(name) (!strcmp(f, name))
    #define OUT(type, ...) do { *out = (Val){type, __VA_ARGS__}; return true; } while (0)
    if (IS("map") || IS("filter") || IS("any") || IS("all") || IS("sort_by")) {
        need(e, 2, fmt_str("list.%s(x => ...)", f));
        bool first = is_func(x[0]);     // map(f, list) and list.map(f) both work
        Expr *fe = x[!first], *le = x[first];
        if (!is_func(fe)) error_at(fe->pos, "%s needs a function here, for example: x => x^2", f);
        Val l = as_list(le, f);
        if (IS("map")) { *out = map_list(fe, l, e->pos); return true; }
        if (IS("sort_by")) {
            Val k = map_list(fe, l, e->pos);
            if (!is_scalar(k.t->elem) && k.t->elem->k != K_TEXT) error_at(fe->pos, "sort_by needs a number or text to sort by, not %s", k.t->elem->name);
            OUT(l.t, RT("dn_sort_by", l.v, cstr(l.t->desc + 1), k.v, cstr(k.t->desc + 1)));
        }
        bool filter = IS("filter"), all = IS("all");
        V res = filter ? RT("dn_list", ci(0), cstr("n")) : alloca_(i1), src = load(ptr, offset(l.v, 16));
        if (!filter) LLVMBuildStore(B, cb(all), res);
        Loop lp = loop_begin(load(i64, l.v));
        Val v = {l.t->elem, load(l.t->elem->ll, item_at(src, lp.i, l.t->elem))}, r = apply(fe, &v, 1, e->pos);
        if (r.t->k != K_BOOL) error_at(fe->pos, "%s needs a yes/no question, for example: x => x > 0", f);
        if (filter) {
            BB yes = block("keep"), no = block("skip");
            LLVMBuildCondBr(B, r.v, yes, no);
            at(yes); LLVMBuildStore(B, copy_val(v.v, v.t), RT("dn_list_push", res, cstr(l.t->desc + 1))); LLVMBuildBr(B, no);
            at(no);
        } else {
            V old = load(i1, res);
            LLVMBuildStore(B, all ? LLVMBuildAnd(B, old, r.v, "") : LLVMBuildOr(B, old, r.v, ""), res);
        }
        loop_end(lp);
        if (filter) OUT(l.t, res);
        OUT(&BOOL, load(i1, res));
    }
    if (IS("reduce")) {
        need(e, 3, "list.reduce(start, (total, x) => ...)");
        bool first = is_func(x[0]);
        Expr *fe = first ? x[0] : x[2], *le = first ? x[1] : x[0], *se = first ? x[2] : x[1];
        if (!is_func(fe)) error_at(fe->pos, "reduce needs a function here, for example: (total, x) => total + x");
        Val l = as_list(le, f), start = value(se, want);
        if (start.t->k == K_EMPTY) error_at(se->pos, "I can't tell what goes in this empty list; put it in a variable with a type first");
        if (want && can_coerce(start.t, want)) start = (Val){want, coerce(start, want, se->pos)};
        V acc = alloca_(start.t->ll), src = load(ptr, offset(l.v, 16));
        LLVMBuildStore(B, own(start.v, start.t, se), acc);
        Loop lp = loop_begin(load(i64, l.v));
        Val a[2] = {{start.t, load(start.t->ll, acc)}, {l.t->elem, load(l.t->elem->ll, item_at(src, lp.i, l.t->elem))}};
        LLVMBuildStore(B, coerce(apply(fe, a, 2, e->pos), start.t, fe->pos), acc);
        loop_end(lp);
        OUT(start.t, load(start.t->ll, acc));
    }
    if (IS("contains") || IS("has") || IS("find")) {
        need(e, 2, fmt_str("x.%s(item)", f));
        Val a = value(x[0], NULL);
        bool pos = IS("find");
        if (a.t->k == K_MAP && !pos) OUT(&BOOL, LLVMBuildIsNotNull(B, RT("dn_map_find", a.v, slot_of(as(x[1], a.t->key)), cstr(a.t->desc)), ""));
        V i = NULL;
        if (a.t->k == K_TEXT) i = RT("dn_text_find", a.v, as(x[1], &TEXT));
        else if (a.t->k == K_LIST) i = RT("dn_list_find", a.v, slot_of(as(x[1], a.t->elem)), cstr(a.t->desc + 1));
        else error_at(x[0]->pos, "%s doesn't work on %s", f, a.t->name);
        if (pos) OUT(&NUM, int_num(i));
        OUT(&BOOL, LLVMBuildICmp(B, LLVMIntSGE, i, ci(0), ""));
    }
    if (IS("get")) {
        need(e, 3, "map.get(key, default)");
        Val m = value(x[0], NULL);
        if (m.t->k != K_MAP) error_at(x[0]->pos, "get needs a map, but this is %s", m.t->name);
        V p = RT("dn_map_find", m.v, slot_of(as(x[1], m.t->key)), cstr(m.t->desc)), d = slot_of(as(x[2], m.t->elem));
        OUT(m.t->elem, copy_val(load(m.t->elem->ll, LLVMBuildSelect(B, LLVMBuildIsNull(B, p, ""), d, p, "")), m.t->elem));
    }
    if (IS("keys") || IS("values")) {
        need(e, 1, fmt_str("map.%s()", f));
        Val m = value(x[0], NULL);
        if (m.t->k != K_MAP) error_at(x[0]->pos, "%s needs a map, but this is %s", f, m.t->name);
        OUT(list_of(IS("keys") ? m.t->key : m.t->elem), RT(IS("keys") ? "dn_map_keys" : "dn_map_vals", m.v, cstr(m.t->desc)));
    }
    if (IS("slice")) {
        need(e, 3, "x.slice(from, to), where 'to' isn't included");
        Val a = value(x[0], NULL);
        V i = as_int(x[1]), j = as_int(x[2]);
        if (a.t->k == K_TEXT) OUT(&TEXT, RT("dn_text_slice", a.v, i, j));
        if (a.t->k == K_LIST) OUT(a.t, RT("dn_list_slice", a.v, i, j, cstr(a.t->desc + 1)));
        error_at(x[0]->pos, "slice doesn't work on %s", a.t->name);
    }
    if (IS("reverse")) {
        need(e, 1, "x.reverse()");
        Val a = value(x[0], NULL);
        if (a.t->k == K_TEXT) OUT(&TEXT, RT("dn_text_reverse", a.v));
        if (a.t->k == K_LIST) OUT(a.t, RT("dn_list_reverse", a.v, cstr(a.t->desc + 1)));
        error_at(x[0]->pos, "reverse doesn't work on %s", a.t->name);
    }
    if (IS("split")) { need(e, 2, "text.split(separator)"); V a = as(x[0], &TEXT), b = as(x[1], &TEXT); OUT(list_of(&TEXT), RT("dn_text_split", a, b)); }
    if (IS("trim")) { need(e, 1, "text.trim()"); OUT(&TEXT, RT("dn_text_trim", as(x[0], &TEXT))); }
    if (IS("upper") || IS("lower")) { need(e, 1, fmt_str("text.%s()", f)); OUT(&TEXT, RT("dn_text_case", as(x[0], &TEXT), cb(IS("upper")))); }
    if (IS("replace")) { need(e, 3, "text.replace(old, new)"); V a = as(x[0], &TEXT), b = as(x[1], &TEXT), c = as(x[2], &TEXT); OUT(&TEXT, RT("dn_text_replace", a, b, c)); }
    if (IS("starts") || IS("ends")) { need(e, 2, fmt_str("text.%s(part)", f)); V a = as(x[0], &TEXT), b = as(x[1], &TEXT); OUT(&BOOL, RT("dn_text_edge", a, b, cb(IS("ends")))); }
    if (IS("re") || IS("im") || IS("conj") || IS("arg")) {
        need(e, 1, fmt_str("%s(z)", f));
        V z = as(x[0], &COMPLEX);
        if (IS("re")) OUT(&REAL, part(z, 0));
        if (IS("im")) OUT(&REAL, part(z, 1));
        if (IS("arg")) OUT(&REAL, libm("atan2", 2, (V[]){part(z, 1), part(z, 0)}));
        OUT(&COMPLEX, pair(tvec2, part(z, 0), LLVMBuildFNeg(B, part(z, 1), "")));
    }
    if (IS("rgb")) { need(e, 3, "rgb(red, green, blue), each from 0 to 255"); V a = as(x[0], &REAL), b = as(x[1], &REAL), c = as(x[2], &REAL); OUT(&COLOR, RT("dn_color_rgb", a, b, c)); }
    if (IS("hue")) { need(e, 1, "hue(degrees): 0 is red, 120 green, 240 blue"); OUT(&COLOR, RT("dn_color_hue", as(x[0], &REAL))); }
    if (IS("fade")) { need(e, 2, "fade(color, 0.5)"); V a = as(x[0], &COLOR), b = as(x[1], &REAL); OUT(&COLOR, RT("dn_color_fade", a, b)); }
    if (IS("mix")) { need(e, 3, "mix(color, color, 0.5)"); V a = as(x[0], &COLOR), b = as(x[1], &COLOR), c = as(x[2], &REAL); OUT(&COLOR, RT("dn_color_mix", a, b, c)); }
    if (IS("art")) {
        if (e->n != 3) need(e, 2, "art(width, height), or art(width, height, color)");
        V w = as_int(x[0]), h = as_int(x[1]);
        OUT(&ART, RT("dn_art", w, h, e->n == 3 ? as(x[2], &COLOR) : num_const(0, 0)));
    }
    if (IS("flip_x") || IS("flip_y")) { need(e, 1, fmt_str("art.%s()", f)); OUT(&ART, RT("dn_art_flip", as(x[0], &ART), cb(IS("flip_y")))); }
    if (IS("turn")) { need(e, 1, "art.turn()"); OUT(&ART, RT("dn_art_turn", as(x[0], &ART))); }
    if (IS("crop")) { need(e, 5, "art.crop(x, y, width, height)"); V a = as(x[0], &ART), n[4]; for (int i = 0; i < 4; i++) n[i] = as_int(x[i + 1]); OUT(&ART, RT("dn_art_crop", a, n[0], n[1], n[2], n[3])); }
    if (IS("paste")) { need(e, 4, "art.paste(other, x, y)"); V a = as(x[0], &ART), b = as(x[1], &ART), px = as_int(x[2]), py = as_int(x[3]); OUT(&ART, RT("dn_art_paste", a, b, px, py)); }
    if (IS("pour")) { need(e, 4, "art.pour(x, y, color)"); V a = as(x[0], &ART), px = as_int(x[1]), py = as_int(x[2]); OUT(&ART, RT("dn_art_pour", a, px, py, as(x[3], &COLOR), ink_for(x[0], x[3]))); }
    if (IS("colors")) { need(e, 1, "art.colors()"); OUT(list_of(&COLOR), RT("dn_art_colors", as(x[0], &ART))); }
    if (IS("code")) { need(e, 2, "art.code(\"name\")"); V a = as(x[0], &ART); OUT(&TEXT, RT("dn_art_code", a, as(x[1], &TEXT))); }
    if (IS("show")) { need(e, 1, "show(art)"); RT("dn_show", as(x[0], &ART)); OUT(&NONE, NULL); }
    if (IS("save")) {
        if (e->n < 2 || e->n > 4) need(e, 2, "art.save(\"heart.png\", scale), or frames.save(\"heart.gif\", scale, frames_per_second)");
        Val a = value(x[0], NULL);
        bool many = a.t == list_of(&ART);
        if (!many) coerce(a, &ART, x[0]->pos);
        V path = as(x[1], &TEXT), scale = e->n > 2 ? as_int(x[2]) : ci(1), fps = e->n > 3 ? as(x[3], &REAL) : cr(10);
        RT("dn_art_save", many ? load(ptr, offset(a.v, 16)) : slot_of(a.v), many ? load(i64, a.v) : ci(1), path, scale, fps);
        OUT(&NONE, NULL);
    }
    if (IS("fft") || IS("ifft")) { need(e, 1, fmt_str("%s(list)", f)); OUT(list_of(&COMPLEX), RT("dn_fft", as(x[0], list_of(&COMPLEX)), cb(IS("ifft")))); }
    if (IS("roots")) { need(e, 1, "roots([1, 0, -4]) for x^2 - 4"); OUT(list_of(&COMPLEX), RT("dn_roots", as(x[0], list_of(&REAL)))); }
    if (IS("read_file")) { need(e, 1, "read_file(path)"); OUT(&TEXT, RT("dn_read_file", as(x[0], &TEXT))); }
    if (IS("write_file") || IS("append_file")) {
        need(e, 2, fmt_str("%s(path, text)", f));
        V a = as(x[0], &TEXT), b = as(x[1], &TEXT);
        RT("dn_write_file", a, b, cb(IS("append_file")));
        OUT(&NONE, NULL);
    }
    if (IS("file_exists")) { need(e, 1, "file_exists(path)"); OUT(&BOOL, RT("dn_file_exists", as(x[0], &TEXT))); }
    if (IS("args")) { need(e, 0, "args()"); OUT(list_of(&TEXT), call_rt("dn_args", 0, NULL)); }
    if (IS("clock")) { need(e, 0, "clock()"); OUT(&REAL, call_rt("dn_clock", 0, NULL)); }
    if (IS("formula")) {
        need(e, 1, "formula(f) or formula(f')");
        if (x[0]->kind == E_LAMBDA) OUT(&TEXT, cstr(formula(simplify(x[0]->a))));
        Func *g = func_arg(x[0]);
        if (g->kind != F_MATH) error_at(x[0]->pos, "only functions written as %s(x) = ... have a formula", g->name);
        OUT(&TEXT, cstr(formula(simplify(g->expr))));
    }
    if (IS("plot")) {   // plot(f, g, from, to) or plot(f, from, to, "file.png")
        int n = 0;
        while (n < e->n && is_func(x[n])) n++;
        if (!n || n > 8 || (e->n != n + 2 && e->n != n + 3)) error_at(e->pos, "usage: plot(f, from, to), with up to 8 functions and optionally a .png file name at the end");
        V fns = alloca_(LLVMArrayType2(ptr, (unsigned)n)), names = alloca_(LLVMArrayType2(ptr, (unsigned)n));
        for (int i = 0; i < n; i++) {
            LLVMBuildStore(B, real_function(x[i]), offset(fns, 8L * i));
            LLVMBuildStore(B, cstr(x[i]->kind == E_ID ? fmt_str("%s%.*s", x[i]->s, x[i]->primes, "\'\'\'\'\'\'\'\'") : formula(x[i]->a)), offset(names, 8L * i));
        }
        V a = as(x[n], &REAL), b = as(x[n + 1], &REAL), file = e->n == n + 3 ? as(x[n + 2], &TEXT) : LLVMConstNull(ptr);
        LT ft = LLVMFunctionType(tvoid, (LT[]){ptr, ptr, i32, f64, f64, ptr}, 6, false);
        V g = LLVMGetNamedFunction(M, "dng_plot");
        if (!g) g = LLVMAddFunction(M, "dng_plot", ft);
        info.game = true;
        LLVMBuildCall2(B, ft, g, (V[]){fns, names, ci32(n), a, b, file}, 6, "");
        OUT(&NONE, NULL);
    }
    return false;
    #undef IS
}
static Val gen_builtin(Expr *e, Type *want) {
    const char *f = e->a->s;
    Expr **x = e->args;
    #define IS(name) (!strcmp(f, name))
    #define R(type, ...) return (Val){type, __VA_ARGS__}
    if (IS("print")) {
        if (!e->n) RT("dn_print", cstr(""), cb(true));
        for (int i = 0; i < e->n; i++) RT("dn_print", to_text(value(x[i], NULL)), cb(i == e->n - 1));
        R(&NONE, NULL);
    }
    static const char *m1[][2] = {{"sin", "sin"}, {"cos", "cos"}, {"tan", "tan"}, {"asin", "asin"}, {"acos", "acos"}, {"atan", "atan"},
        {"sinh", "sinh"}, {"cosh", "cosh"}, {"tanh", "tanh"}, {"exp", "exp"}, {"ln", "log"}, {"log10", "log10"}, {"sqrt", "sqrt"}};
    for (int i = 0; i < 13; i++) if (IS(m1[i][0])) {
        need(e, 1, fmt_str("%s(x)", f));
        Val c = value(x[0], NULL);
        if (c.t->k == K_COMPLEX) {
            const char *k = IS("exp") ? "e" : IS("ln") ? "l" : IS("sqrt") ? "q" : IS("sin") ? "s" : IS("cos") ? "c" : IS("tan") ? "t" : NULL;
            if (!k) error_at(e->pos, "%s doesn't work on complex numbers", f);
            R(&COMPLEX, RT("dn_c_fn", c.v, ci32(*k)));
        }
        V a = coerce(c, &REAL, x[0]->pos);
        R(&REAL, libm(m1[i][1], 1, &a));
    }
    if (IS("atan2")) { need(e, 2, "atan2(y, x)"); V a[2]; a[0] = as(x[0], &REAL); a[1] = as(x[1], &REAL); R(&REAL, libm("atan2", 2, a)); }
    if (IS("abs")) {
        need(e, 1, "abs(x)");
        Val a = value(x[0], NULL);
        if (a.t->k == K_NUM) R(&NUM, RT("dn_num_abs", a.v));
        if (a.t->k == K_COMPLEX) R(&REAL, libm("hypot", 2, (V[]){part(a.v, 0), part(a.v, 1)}));
        V r = coerce(a, &REAL, x[0]->pos);
        R(&REAL, libm("fabs", 1, &r));
    }
    if (IS("floor") || IS("ceil") || IS("round")) {
        need(e, 1, fmt_str("%s(x)", f));
        Val a = value(x[0], NULL);
        if (a.t->k == K_NUM) R(&NUM, RT(fmt_str("dn_num_%s", f), a.v));
        V r = coerce(a, &REAL, x[0]->pos);
        R(&NUM, RT("dn_num_of_real", libm(f, 1, &r)));
    }
    if (IS("min") || IS("max")) {
        if (e->n < 2) error_at(e->pos, "usage: %s(a, b, ...)", f);
        Val a = value(x[0], NULL);
        for (int i = 1; i < e->n; i++) {
            Val b = value(x[i], NULL);
            Type *t = can_coerce(a.t, b.t) ? b.t : a.t;
            if (!is_scalar(t)) error_at(x[i]->pos, "%s needs numbers", f);
            a = (Val){t, coerce(a, t, x[0]->pos)}; b = (Val){t, coerce(b, t, x[i]->pos)};
            a.v = LLVMBuildSelect(B, compare(f[1] == 'i' ? OP_LE : OP_GE, a, b, e->pos), a.v, b.v, "");
        }
        return a;
    }
    if (IS("gcd") || IS("lcm")) {
        need(e, 2, fmt_str("%s(a, b)", f));
        V a = as(x[0], &NUM), b = as(x[1], &NUM), g = RT("dn_num_gcd", a, b);
        if (f[0] == 'g') R(&NUM, g);
        R(&NUM, RT("dn_num_abs", RT("dn_num_mul", RT("dn_num_div", a, g), b)));
    }
    if (IS("real")) {
        need(e, 1, "real(x)");
        Val a = value(x[0], NULL);
        if (a.t->k == K_TEXT) a = (Val){&NUM, RT("dn_num_parse", a.v)};
        if (a.t->k == K_LIST) R(list_of(&REAL), a.t->elem->k == K_REAL ? copy_val(a.v, a.t) : coerce(a, list_of(&REAL), x[0]->pos));
        R(&REAL, coerce(a, &REAL, x[0]->pos));
    }
    if (IS("num")) {
        need(e, 1, "num(x)");
        Val a = value(x[0], NULL);
        if (a.t->k == K_TEXT) R(&NUM, RT("dn_num_parse", a.v));
        if (a.t->k == K_REAL) R(&NUM, RT("dn_num_of_real", a.v));
        R(&NUM, coerce(a, &NUM, x[0]->pos));
    }
    if (IS("text")) { need(e, 1, "text(x)"); R(&TEXT, to_text(value(x[0], NULL))); }
    if (IS("input")) { if (e->n > 1) need(e, 1, "input(\"question\")"); R(&TEXT, RT("dn_input", e->n ? as(x[0], &TEXT) : cstr(""))); }
    if (IS("random")) {
        if (!e->n) R(&REAL, call_rt("dn_random", 0, NULL));
        need(e, 2, "random() for a real between 0 and 1, or random(1, 6) for a whole number");
        V a = as(x[0], &NUM), b = as(x[1], &NUM);
        R(&NUM, RT("dn_random_int", a, b));
    }
    if (IS("vec2")) { need(e, 2, "vec2(x, y)"); V a = as(x[0], &REAL), b = as(x[1], &REAL); R(&VEC2, pair(tvec2, a, b)); }
    if (IS("vec")) { Expr l = *e; l.kind = E_LIST; Type *t = list_of(&REAL); R(t, coerce(gen_list(&l, t), t, e->pos)); }
    if (IS("mat")) {
        Expr l = *e; l.kind = E_LIST;
        Type *t = list_of(list_of(&REAL));
        if (!e->n) error_at(e->pos, "usage: mat([1, 2], [3, 4])");
        if (e->n == 1) { Val a = value(x[0], t); if (a.t == t) R(&MAT, RT("dn_mat", a.v)); }
        for (int i = 0; i < e->n; i++) if (x[i]->kind != E_LIST && x[i]->kind != E_ID) error_at(x[i]->pos, "each row of a matrix is a list, for example: mat([1, 2], [3, 4])");
        R(&MAT, RT("dn_mat", coerce(gen_list(&l, t), t, e->pos)));
    }
    if (IS("fill")) {   // fill(n, value)
        need(e, 2, "fill(count, value)");
        V n = as_int(x[0]);
        Val v = value(x[1], want && want->k == K_LIST ? want->elem : NULL);
        if (want && want->k == K_LIST && can_coerce(v.t, want->elem)) v = (Val){want->elem, coerce(v, want->elem, e->pos)};
        if (v.t->k == K_EMPTY) error_at(x[1]->pos, "I can't tell what goes in this empty list");
        V neg = LLVMBuildICmp(B, LLVMIntSLT, n, ci(0), "");
        n = LLVMBuildSelect(B, neg, ci(0), n, "");
        V l = RT("dn_list", n, cstr(v.t->desc)), data = load(ptr, offset(l, 16));
        BB pre = LLVMGetInsertBlock(B), loop = block("fill"), body = block("fillbody"), end = block("fillend");
        LLVMBuildBr(B, loop); at(loop);
        V i = LLVMBuildPhi(B, i64, "");
        LLVMBuildCondBr(B, LLVMBuildICmp(B, LLVMIntSLT, i, n, ""), body, end);
        at(body);
        V o = LLVMBuildMul(B, i, ci(stride(v.t)), "");
        V item = copy_val(v.v, v.t);
        LLVMBuildStore(B, item, LLVMBuildGEP2(B, i8, data, &o, 1, ""));
        V next = LLVMBuildAdd(B, i, ci(1), "");
        LLVMBuildBr(B, loop);
        LLVMAddIncoming(i, (V[]){ci(0), next}, (BB[]){pre, body}, 2);
        at(end);
        R(list_of(v.t), l);
    }
    if (IS("sum") || IS("sort")) {
        need(e, 1, fmt_str("%s(list)", f));
        Val a = value(x[0], NULL);
        if (a.t->k == K_LIST && IS("sum") && is_scalar(a.t->elem)) R(a.t->elem, RT(a.t->elem->k == K_REAL ? "dn_sum_r" : "dn_sum_n", a.v));
        if (a.t->k == K_LIST && IS("sort") && (is_scalar(a.t->elem) || a.t->elem->k == K_TEXT)) R(a.t, RT("dn_sort", a.v, cstr(a.t->desc + 1)));
        error_at(x[0]->pos, "%s doesn't work on %s", f, a.t->name);
    }
    if (IS("merge") || IS("join")) {
        need(e, 2, fmt_str("%s(left, right)", f));
        Val a = value(x[0], want), b = value(x[1], a.t);
        if (IS("join") && b.t->k == K_TEXT) R(&TEXT, RT("dn_text_join", coerce(a, list_of(&TEXT), x[0]->pos), b.v));
        Type *t = can_coerce(a.t, b.t) ? b.t : a.t;
        if (t->k != K_LIST) error_at(x[0]->pos, "%s needs two lists", f);
        if (IS("merge") && !is_scalar(t->elem) && t->elem->k != K_TEXT) error_at(e->pos, "merge needs lists of numbers or text");
        R(t, RT(IS("merge") ? "dn_merge" : "dn_list_concat", coerce(a, t, x[0]->pos), coerce(b, t, x[1]->pos), cstr(t->desc + 1)));
    }
    if (IS("dot") || IS("dist")) {
        need(e, 2, fmt_str("%s(a, b)", f));
        Val a = value(x[0], NULL), b = value(x[1], NULL);
        if (a.t->k == K_VEC2 && b.t->k == K_VEC2) {
            if (IS("dist")) { Val d = arith(OP_SUB, a, b, e->pos); R(&REAL, libm("hypot", 2, (V[]){part(d.v, 0), part(d.v, 1)})); }
            R(&REAL, LLVMBuildFAdd(B, LLVMBuildFMul(B, part(a.v, 0), part(b.v, 0), ""), LLVMBuildFMul(B, part(a.v, 1), part(b.v, 1), ""), ""));
        }
        if (a.t->k != K_LIST || b.t->k != K_LIST || !is_scalar(a.t->elem) || !is_scalar(b.t->elem)) error_at(e->pos, "%s needs two vectors", f);
        if (IS("dist")) {
            Type *t = list_of(&REAL);
            V d = RT("dn_vec_op", coerce(a, t, e->pos), coerce(b, t, e->pos), ci32('-'), cb(true)), s = RT("dn_dot_r", d, d);
            R(&REAL, libm("sqrt", 1, &s));
        }
        Type *t = can_coerce(a.t, b.t) ? b.t : a.t;
        R(t->elem, RT(t->elem->k == K_REAL ? "dn_dot_r" : "dn_dot_n", coerce(a, t, e->pos), coerce(b, t, e->pos)));
    }
    if (IS("norm") || IS("unit")) {
        need(e, 1, fmt_str("%s(v)", f));
        Val a = value(x[0], NULL);
        if (a.t->k == K_VEC2) {
            V n = libm("hypot", 2, (V[]){part(a.v, 0), part(a.v, 1)});
            if (IS("norm")) R(&REAL, n);
            n = LLVMBuildSelect(B, LLVMBuildFCmp(B, LLVMRealOEQ, n, cr(0), ""), cr(1), n, "");
            return arith(OP_DIV, a, (Val){&REAL, n}, e->pos);
        }
        V l = coerce(a, list_of(&REAL), x[0]->pos), s = RT("dn_dot_r", l, l), n = libm("sqrt", 1, &s);
        if (IS("norm")) R(&REAL, n);
        n = LLVMBuildSelect(B, LLVMBuildFCmp(B, LLVMRealOEQ, n, cr(0), ""), cr(1), n, "");
        return arith(OP_DIV, (Val){list_of(&REAL), l}, (Val){&REAL, n}, e->pos);
    }
    if (IS("transpose")) { need(e, 1, "transpose(m)"); R(&MAT, RT("dn_transpose", as(x[0], &MAT))); }
    if (IS("inverse")) { need(e, 1, "inverse(m)"); R(&MAT, RT("dn_inverse", as(x[0], &MAT))); }
    if (IS("det")) { need(e, 1, "det(m)"); R(&REAL, RT("dn_det", as(x[0], &MAT))); }
    if (IS("identity")) { need(e, 1, "identity(size)"); R(&MAT, RT("dn_identity", as(x[0], &NUM))); }
    if (IS("solve")) { need(e, 2, "solve(A, b)"); V a = as(x[0], &MAT), b = as(x[1], list_of(&REAL)); R(list_of(&REAL), RT("dn_solve", a, b)); }
    if (IS("integral")) { need(e, 3, "integral(f, from, to)"); V g = real_function(x[0]), a = as(x[1], &REAL), b = as(x[2], &REAL); R(&REAL, RT("dn_integral", g, a, b)); }
    if (IS("root")) { need(e, 2, "root(f, starting_guess)"); V g = real_function(x[0]), a = as(x[1], &REAL); R(&REAL, RT("dn_find_root", g, a)); }
    { Val r; if (gen_builtin2(e, want, &r)) return r; }
    if (IS("stop")) {
        need(e, 1, "stop(\"message\")");
        RT("dn_fail_msg", as(x[0], &TEXT));
        LLVMBuildUnreachable(B); at(block("dead"));
        R(&NONE, NULL);
    }
    if (IS("__root")) {   // made by invert()
        Val a = value(x[0], NULL), k = value(x[1], NULL), old = value(x[2], NULL);
        if (a.t->k == K_NUM && old.t->k == K_NUM && k.t->k == K_NUM) R(&NUM, RT("dn_num_root", a.v, k.v, old.v));
        V p = coerce(a, &REAL, e->pos), q = coerce(k, &REAL, e->pos), r = coerce(old, &REAL, e->pos);
        R(&REAL, RT("dn_root", p, q, r));
    }
    error_at(e->pos, "I don't know a function called '%s'", f);
}

// Game functions live in runtime/game.c. Signature letters: v vec2, r real, t text, k color, a art, n whole number; result b, r, v or - for nothing.
static const struct { const char *name, *sig; } game_fns[] = {
    {"window.start", "-nnt"}, {"window.open", "b"}, {"window.dt", "r"}, {"window.time", "r"}, {"window.close", "-"}, {"window.screenshot", "-t"},
    {"draw.clear", "-k"}, {"draw.circle", "-vrk"}, {"draw.triangle", "-vvvk"}, {"draw.image", "-tvr"}, {"draw.art", "-avr"}, {"sound.tone", "-rr"}, {"sound.play", "-t"}, {"key.released", "bt"}, {"draw.ring", "-vrrk"}, {"draw.rect", "-vvk"}, {"draw.line", "-vvrk"}, {"draw.heart", "-vrk"}, {"draw.text", "-tvrk"}, {"draw.text_width", "rtr"},
    {"key.down", "bt"}, {"key.pressed", "bt"}, {"mouse.pos", "v"}, {"mouse.down", "b"}, {"mouse.pressed", "b"},
};
static bool is_game(const char *s) { return !strcmp(s, "window") || !strcmp(s, "draw") || !strcmp(s, "key") || !strcmp(s, "mouse") || !strcmp(s, "sound"); }
static Val gen_game(Expr *e) {
    char *name = fmt_str("%s.%s", e->a->a->s, e->a->s);
    for (size_t i = 0; i < sizeof game_fns / sizeof *game_fns; i++) {
        if (strcmp(game_fns[i].name, name)) continue;
        const char *s = game_fns[i].sig;
        if ((int)strlen(s) - 1 != e->n) error_at(e->pos, "%s takes %d values, but got %d", name, (int)strlen(s) - 1, e->n);
        V v[16]; LT t[16]; unsigned k = 0;
        for (int j = 0; j < e->n; j++) switch (s[j + 1]) {
            case 'v': { V a = as(e->args[j], &VEC2); v[k++] = part(a, 0); v[k++] = part(a, 1); break; }
            case 'r': v[k++] = as(e->args[j], &REAL); break;
            case 't': v[k++] = as(e->args[j], &TEXT); break;
            case 'a': v[k++] = as(e->args[j], &ART); break;
            case 'k': v[k++] = RT("dn_color_rgba", as(e->args[j], &COLOR)); break;
            default:  v[k++] = as_int(e->args[j]); break;
        }
        for (unsigned j = 0; j < k; j++) t[j] = LLVMTypeOf(v[j]);
        char *c = fmt_str("dng_%s_%s", e->a->a->s, e->a->s);
        LT rt = s[0] == 'b' ? i32 : s[0] == 'r' ? f64 : s[0] == 'v' ? tvec2 : tvoid, ft = LLVMFunctionType(rt, t, k, false);
        V f = LLVMGetNamedFunction(M, c);
        if (!f) f = LLVMAddFunction(M, c, ft);
        info.game = true;
        V r = LLVMBuildCall2(B, ft, f, v, k, "");
        if (s[0] == 'b') return (Val){&BOOL, LLVMBuildICmp(B, LLVMIntNE, r, ci32(0), "")};
        return (Val){s[0] == 'r' ? &REAL : s[0] == 'v' ? &VEC2 : &NONE, r};
    }
    error_at(e->a->pos, "I don't know '%s'", name);
}
static Val gen_call(Expr *e, Type *want) {
    if (e->a->kind == E_FIELD) {
        Expr *obj = e->a->a; const char *m = e->a->s;
        if (obj->kind == E_ID && !lookup(obj->s) && is_game(obj->s)) return gen_game(e);
        if (!strcmp(m, "before")) { need(e, 1, "x.before(steps)"); return gen_before(obj, as_int(e->args[0])); }
        if (!strcmp(m, "push")) {
            need(e, 1, "list.push(value)");
            Sym *s = root_of(obj);
            Type *hint = NULL;
            if (obj->kind == E_ID && s->t->k == K_LIST) hint = s->t->elem;
            Val v = value(e->args[0], hint);
            Place p = open_place(obj, false);
            if (p.t->k != K_LIST) error_at(e->pos, "push needs a list, but this is %s", p.t->name);
            V x = own(coerce(v, p.t->elem, e->args[0]->pos), p.t->elem, e->args[0]);
            LLVMBuildStore(B, x, RT("dn_list_push", load(ptr, p.addr), cstr(p.t->desc + 1)));
            close_place(p, NULL, 0, 0);
            return (Val){&NONE, NULL};
        }
        if (!strcmp(m, "pop")) {
            need(e, 0, "list.pop()");
            Place p = open_place(obj, false);
            if (p.t->k != K_LIST) error_at(e->pos, "pop needs a list, but this is %s", p.t->name);
            V x = load(p.t->elem->ll, RT("dn_list_pop", load(ptr, p.addr), cstr(p.t->desc + 1)));
            close_place(p, NULL, 0, 0);
            return (Val){p.t->elem, x};
        }
        if (!strcmp(m, "remove")) {
            need(e, 1, "list.remove(index) or map.remove(key)");
            Place p = open_place(obj, false);
            if (p.t->k == K_MAP) RT("dn_map_remove", load(ptr, p.addr), slot_of(as(e->args[0], p.t->key)), cstr(p.t->desc));
            else if (p.t->k == K_LIST) RT("dn_list_remove", load(ptr, p.addr), as_int(e->args[0]), cstr(p.t->desc + 1));
            else error_at(e->pos, "remove needs a list or a map, but this is %s", p.t->name);
            close_place(p, NULL, 0, 0);
            return (Val){&NONE, NULL};
        }
        // x.f(a) is another way to write f(x, a)
        Expr *c = mk(E_CALL, e->pos);
        c->a = mk_id(m, e->a->pos);
        c->n = e->n + 1;
        c->args = xalloc(sizeof(Expr *) * (size_t)c->n);
        c->args[0] = obj;
        for (int i = 0; i < e->n; i++) c->args[i + 1] = e->args[i];
        for (int i = 0; i < e->nnames; i++) if (e->names[i]) error_at(e->args[i]->pos, "only structs and enums take values by name");
        return gen_call(c, want);
    }
    Func *f = find_func(e->a->s);
    if (f && e->a->primes) f = derivative_of(f, e->a->primes, e->pos);
    else if (e->a->primes) error_at(e->pos, "only your own functions have derivatives: define g(x) = %s(x), then use g'", e->a->s);
    if (f) return call_args(f, e);
    { Type *t; int k; VariantDef *d = find_variant(e->a->s, &t, &k); if (d) return construct(d, t, k, e); }
    for (int i = 0; i < e->nnames; i++) if (e->names[i]) error_at(e->args[i]->pos, "only structs and enums take values by name");
    if (lookup(e->a->s)) error_at(e->pos, "%s is a variable, not a function; to multiply, write %s * (...)", e->a->s, e->a->s);
    return gen_builtin(e, want);
}

// ---------- bonds ----------
static void collect_ids(Expr *e, NameList **l) {
    if (!e) return;
    if (e->kind == E_MATCH || e->kind == E_LAMBDA) error_at(e->pos, "this is too complicated for a bond; put it in a function");
    if (e->kind == E_ID) {
        for (NameList *n = *l; n; n = n->next) if (!strcmp(n->name, e->s)) return;
        NameList *n = xalloc(sizeof *n); n->name = e->s; n->next = *l; *l = n;
        return;
    }
    if (!(e->kind == E_CALL && e->a->kind == E_ID)) collect_ids(e->a, l);
    collect_ids(e->b, l); collect_ids(e->c, l);
    for (int i = 0; i < e->n; i++) collect_ids(e->args[i], l);
}
static void find_bonded(Stmt *s, NameList **l) {
    if (!s) return;
    if (s->kind == S_BOND) { collect_ids(s->a, l); collect_ids(s->b, l); }
    if (s->kind == S_ART) for (int i = -1; i < s->art->n; i++) { Expr id = {.kind = E_ID, .s = i < 0 ? s->names[0] : s->art->names[i]}; collect_ids(&id, l); }
    if (s->kind == S_WHY) for (int i = 0; i < s->n; i++) { Expr id = {.kind = E_ID, .s = s->names[i]}; collect_ids(&id, l); }
    find_bonded(s->body, l); find_bonded(s->other, l);
    for (int i = 0; i < s->nlist; i++) find_bonded(s->list[i], l);
}
static void find_why(Stmt *s, NameList **l) {   // variables explained inside functions
    if (!s) return;
    if (s->kind == S_WHY) find_bonded(s, l);
    find_why(s->body, l); find_why(s->other, l);
    for (int i = 0; i < s->nlist; i++) find_why(s->list[i], l);
}
static bool in_list(NameList *l, const char *n) { for (; l; l = l->next) if (!strcmp(l->name, n)) return true; return false; }

// Bind every bond variable to the value in its cell; `target` can be overridden.
static void bind(Sym **v, int n, V vars, int target, V with) {
    for (int i = 0; i < n; i++) {
        V x = i == target && with ? with : load(v[i]->t->ll, load(ptr, offset(vars, 8L * i)));
        if (i == target && !with && v[i]->t->k == K_NUM)   // unknown so far: read as 0
            x = LLVMBuildSelect(B, LLVMBuildICmp(B, LLVMIntEQ, part(x, 1), ci(0), ""), LLVMBuildSelect(B, LLVMBuildICmp(B, LLVMIntEQ, part(x, 0), ci(0), ""), num_const(0, 1), x, ""), x, "");
        declare(v[i]->name, v[i]->t, Y_VALUE, x, true, (Pos){0});
    }
}
static V residual(Stmt *s, Type *t) {
    Val a = value(s->a, NULL), b = value(s->b, NULL);
    return arith(OP_SUB, (Val){t, coerce(a, t, s->pos)}, (Val){t, coerce(b, t, s->pos)}, s->pos).v;
}
static V bond_fn(const char *n, LT ret) { return LLVMAddFunction(M, n, LLVMFunctionType(ret, &ptr, 1, false)); }
static V solver(Stmt *s, Sym **v, int n, int k, int method) {
    V volatile fn = bond_fn("solve", tvoid), g = NULL;
    jmp_buf jb, *outer = trying;
    Ctx saved = cx;
    BB volatile pos = LLVMGetInsertBlock(B);
    Inst *before = insts;
    int depth = inst_depth;
    if (setjmp(jb)) {   // this method doesn't work for this equation
        trying = outer;
        inst_depth = depth;
        cx = saved;
        LLVMPositionBuilderAtEnd(B, pos);
        while (insts != before) {   // drop half-made helper functions
            if (!insts->done) { LLVMReplaceAllUsesWith(insts->fn, LLVMGetUndef(ptr)); LLVMDeleteFunction(insts->fn); }
            else insts->f = NULL;   // complete but may use a dropped one: never reuse
            insts = insts->next;
        }
        LLVMDeleteFunction(fn);
        if (g) LLVMDeleteFunction(g);
        return NULL;
    }
    trying = &jb;
    Type *t = v[k]->t;
    Ctx old = enter(fn, &NONE);
    V vars = LLVMGetParam(fn, 0), out = NULL;
    if (method == 0) {
        Expr *e = invert(s->a, s->b, v[k]->name);
        if (!e) error_at(s->pos, "no inverse");
        bind(v, n, vars, k, NULL);
        out = as(simplify(e), t);
    } else if (t->k == K_REAL) {
        g = LLVMAddFunction(M, "residual", LLVMFunctionType(f64, (LT[]){ptr, f64}, 2, false));
        Ctx o2 = enter(g, &REAL);
        bind(v, n, LLVMGetParam(g, 0), k, LLVMGetParam(g, 1));
        LLVMBuildRet(B, residual(s, &REAL));
        leave(o2);
        out = RT("dn_newton", g, vars, load(f64, load(ptr, offset(vars, 8L * k))));
    } else if (t->k == K_NUM) {   // exact, if the equation is linear in this variable
        V r[2];
        for (int i = 0; i < 2; i++) {
            cx.scope = NULL;
            bind(v, n, vars, k, num_const(i, 1));
            r[i] = residual(s, &NUM);
        }
        out = RT("dn_num_div", RT("dn_num_sub", num_const(0, 1), r[0]), RT("dn_num_sub", r[1], r[0]));
    } else if (t->k == K_COLOR) {   // exact, if every channel is linear in this variable
        V sides = alloca_(LLVMArrayType2(tnum, 4));
        for (int i = 0; i < 2; i++) {
            float x = i ? 255 : 0;
            cx.scope = NULL;
            bind(v, n, vars, k, color_const((Color4){x, x, x, 255}));
            LLVMBuildStore(B, as(s->a, &COLOR), offset(sides, 32L * i));
            LLVMBuildStore(B, as(s->b, &COLOR), offset(sides, 32L * i + 16));
        }
        out = RT("dn_color_solve", sides);
    } else error_at(s->pos, "no method");
    LLVMBuildStore(B, out, load(ptr, offset(vars, 8L * k)));
    LLVMBuildRetVoid(B);
    leave(old);
    trying = outer;
    return fn;
}
// Compiles the parts of a bond. v: its variables; out: the arguments shared by dn_bond and dn_type_bond.
static void compile_bond(Stmt *s, Sym **v, int n, V out[9]) {
    bool rate = s->op == BOND_RATE, limit = s->op == BOND_LIMIT;
    int lhs = -1;
    if (s->a->kind == E_ID) for (int i = 0; i < n; i++) if (!strcmp(s->a->s, v[i]->name)) lhs = i;
    V check = LLVMConstNull(ptr), resid = check;
    int kind = 0;
    if (rate) {
        if (s->a->primes > 1) error_at(s->a->pos, "bonds describe how fast a variable changes; for %s'' use two: bond %s' == speed and bond speed' == ...", s->a->s, s->a->s);
        if (lhs < 0 || v[lhs]->kind != Y_CELL) error_at(s->a->pos, "%s must be a variable declared with var", s->a->s);
        Type *t = v[lhs]->t;
        if (t->k != K_REAL && t->k != K_VEC2 && t->k != K_COMPLEX) error_at(s->a->pos, "%s is %s, but only real, vec2 and complex variables can move with time", s->a->s, t->name);
        if (v[lhs]->flows) error_at(s->a->pos, "%s' already has a bond", s->a->s);
        v[lhs]->flows = true;
        kind = t->desc[0];
        resid = LLVMAddFunction(M, "speed", LLVMFunctionType(tvoid, (LT[]){ptr, ptr}, 2, false));
        Ctx old = enter(resid, &NONE);
        bind(v, n, LLVMGetParam(resid, 0), -1, NULL);
        LLVMBuildStore(B, as(s->b, t), LLVMGetParam(resid, 1));
        LLVMBuildRetVoid(B);
        leave(old);
    } else {
        // Check function first: it also reports type errors in the equation.
        check = bond_fn("holds", i1);
        LLVMAddAttributeAtIndex(check, 0, LLVMCreateEnumAttribute(C, LLVMGetEnumAttributeKindForName("zeroext", 7), 0));
        Ctx old = enter(check, &BOOL);
        bind(v, n, LLVMGetParam(check, 0), -1, NULL);
        Val a = value(s->a, NULL), b = value(s->b, NULL);
        bool scalar = is_scalar(a.t) && is_scalar(b.t), exact = a.t->k == K_NUM && b.t->k == K_NUM;
        if (limit && !scalar) error_at(s->pos, "a limit works between numbers, not %s and %s", a.t->name, b.t->name);
        V ok = close_to(a, b, s->pos);
        if (limit) ok = LLVMBuildOr(B, ok, compare(OP_LE, a, b, s->pos), "");
        LLVMBuildRet(B, ok);
        leave(old);
        if (s->op == BOND_EQUAL && scalar) {
            kind = exact ? 'n' : 'r';
            resid = LLVMAddFunction(M, "residual", LLVMFunctionType(tvoid, (LT[]){ptr, ptr}, 2, false));
            old = enter(resid, &NONE);
            bind(v, n, LLVMGetParam(resid, 0), -1, NULL);
            LLVMBuildStore(B, residual(s, exact ? &NUM : &REAL), LLVMGetParam(resid, 1));
            LLVMBuildRetVoid(B);
            leave(old);
        }
    }
    V *solve = xalloc(sizeof(V) * (size_t)n);
    for (int i = 0; i < n; i++) {
        solve[i] = NULL;
        if (v[i]->kind == Y_CELL && !rate && (s->op != BOND_WISH || i == lhs)) {
            solve[i] = solver(s, v, n, i, 0);
            if (!solve[i]) solve[i] = solver(s, v, n, i, 1);
        }
        if (!solve[i]) solve[i] = LLVMConstNull(ptr);
    }
    if (s->op == BOND_WISH) {
        if (lhs < 0 || v[lhs]->kind != Y_CELL) error_at(s->a->pos, "%s must be a variable declared with var", s->a->s);
        if (LLVMIsNull(solve[lhs])) error_at(s->pos, "I can't work out %s from this wish", s->a->s);
    }
    V table = LLVMAddGlobal(M, LLVMArrayType2(ptr, (unsigned)n), "solvers");
    LLVMSetInitializer(table, LLVMConstArray2(ptr, solve, (unsigned)n));
    LLVMSetLinkage(table, LLVMInternalLinkage);
    V all[] = {ci32(n), table, check, resid, ci32(s->op), ci32(kind), ci32(lhs), ci32(s->pos.line), cstr(s->text)};
    memcpy(out, all, sizeof all);
}
static bool here(Sym *y) { return y->block == cx.block && (cx.top || cx.block != 0); }
static int bond_syms(Stmt *s, NameList *ids, Sym **v, int n, int *free) {   // adds to the n already in v
    for (NameList *l = ids; l; l = l->next) {
        Sym *y = lookup(l->name);
        bool have = false;
        for (int i = 0; i < n; i++) have |= v[i] == y;
        if (!y || have) continue;    // pi, e, or an error reported elsewhere
        if (n == 64) error_at(s->pos, "this bond has too many variables");
        if (y->kind == Y_CELL) {
            if (!here(y)) error_at(s->pos, "%s was created in a different block; a bond belongs right next to its variables", y->name);
            ++*free;
        } else if (!y->constant) error_at(s->pos, "%s can't be used in this bond", y->name);
        v[n++] = y;
    }
    return n;
}
static V bond_cells(Sym **v, int n) {
    V arr = alloca_(LLVMArrayType2(ptr, (unsigned)n));
    for (int i = 0; i < n; i++) {
        V cell = v[i]->v;
        if (v[i]->kind != Y_CELL) {
            V slot = slot_of(read_sym(v[i]));
            cell = alloca_(tcell);
            RT("dn_const_cell", cell, slot, cstr(v[i]->name), cstr(v[i]->t->desc));
        }
        LLVMBuildStore(B, cell, offset(arr, 8L * i));
    }
    return arr;
}
// Bonds about pictures: heart[x, y] == ... holds for every pixel. x and y are names for its place.
static bool is_pixels(Expr *e) {
    if (e->kind != E_INDEX || !e->c || e->a->kind != E_ID || e->b->kind != E_ID || e->c->kind != E_ID) return false;
    Sym *y = lookup(e->a->s);
    return y && y->t->k == K_ART;
}
static bool only_size(Expr *e, const char *art) {    // does e use this art for nothing but its width and height?
    if (!e) return true;
    if (e->kind == E_ID) return strcmp(e->s, art) != 0;
    if (e->kind == E_FIELD && e->a->kind == E_ID && (!strcmp(e->s, "width") || !strcmp(e->s, "height"))) return true;
    if (!(e->kind == E_CALL && e->a->kind == E_ID) && !only_size(e->a, art)) return false;
    if (!only_size(e->b, art) || !only_size(e->c, art)) return false;
    for (int i = 0; i < e->n; i++) if (!only_size(e->args[i], art)) return false;
    return true;
}
enum { INKS = 1, PLACES, PIXELS, MIRROR };     // runtime/bond.c uses the same numbers
static void gen_pixel_bond(Stmt *s) {
    Expr *l = s->a, *r = s->b;
    const char *x = l->b->s, *y = l->c->s;
    if (!strcmp(x, y)) error_at(l->c->pos, "the two directions need different names, for example: %s[x, y]", l->a->s);
    Sym *art = lookup(l->a->s), *from = r->kind == E_INDEX && r->c && r->a->kind == E_ID && strcmp(r->a->s, x) && strcmp(r->a->s, y) ? lookup(r->a->s) : NULL;
    if (art->kind != Y_CELL) error_at(l->a->pos, "%s must be a variable declared with var or art", art->name);
    if (!here(art)) error_at(s->pos, "%s was created in a different block; a bond belongs right next to its variables", art->name);
    bool places = from && from->t->k == K_ART && from->kind == Y_CELL, mirror = places && from == art;
    if (!only_size(mirror ? r->b : r, art->name) || (mirror && !only_size(r->c, art->name)))
        error_at(r->pos, "%s can't be worked out from itself, except by a mirror, for example: bond %s[%s, %s] == %s[%s.width - 1 - %s, %s]", art->name, art->name, x, y, art->name, art->name, x, y);
    NameList *ids = NULL, *used = NULL;
    if (mirror) { collect_ids(r->b, &ids); collect_ids(r->c, &ids); } else collect_ids(r, &ids);
    for (; ids; ids = ids->next) if (strcmp(ids->name, x) && strcmp(ids->name, y)) { NameList *k = xalloc(sizeof *k); *k = (NameList){ids->name, used}; used = k; }
    Sym *v[64] = {art, from};
    int free = 0, n = bond_syms(s, used, v, places && !mirror ? 2 : 1, &free);
    if (places && !here(from)) error_at(s->pos, "%s was created in a different block; a bond belongs right next to its variables", from->name);
    V fn = LLVMAddFunction(M, "pixel", LLVMFunctionType(tvoid, (LT[]){ptr, i64, i64, ptr}, 4, false));
    Ctx old = enter(fn, &NONE);
    bind(v, n, LLVMGetParam(fn, 0), -1, NULL);
    cx.block = next_block++;
    declare((char *)x, &NUM, Y_VALUE, int_num(LLVMGetParam(fn, 1)), true, l->b->pos);
    declare((char *)y, &NUM, Y_VALUE, int_num(LLVMGetParam(fn, 2)), true, l->c->pos);
    V out = LLVMGetParam(fn, 3);
    if (places) { V px = as_int(r->b), py = as_int(r->c); LLVMBuildStore(B, px, out); LLVMBuildStore(B, py, offset(out, 8)); }
    else LLVMBuildStore(B, as(r, &COLOR), out);
    LLVMBuildRetVoid(B);
    leave(old);
    RT("dn_picture", bond_cells(v, n), ci32(n), ci32(mirror ? MIRROR : places ? PLACES : PIXELS), fn, ci32(s->pos.line), cstr(s->text));
}
static void gen_bond(Stmt *s) {
    if (s->op == BOND_EQUAL && is_pixels(s->a)) { gen_pixel_bond(s); return; }
    NameList *ids = NULL;
    collect_ids(s->a, &ids); collect_ids(s->b, &ids);
    Sym *v[64]; int free = 0, n = bond_syms(s, ids, v, 0, &free);
    V a[10];
    compile_bond(s, v, n, a + 1);
    if (!free) error_at(s->pos, "a bond needs at least one variable declared with var");
    a[0] = bond_cells(v, n);
    call_rt("dn_bond", 10, a);
}
static void register_bonds(TypeDef *d, int id) {    // bonds inside a struct: their variables are its fields
    VariantDef *f = &d->v[0];
    if (d->bonds && f->n > 30) error_at(d->pos, "a struct with bonds can have at most 30 fields");
    for (Stmt *s = d->bonds; s; s = s->other) {
        if (s->op == BOND_RATE) error_at(s->pos, "time only moves whole variables, so this bond belongs outside of the struct");
        NameList *ids = NULL;
        collect_ids(s->a, &ids); collect_ids(s->b, &ids);
        Sym *v[64]; V index[64]; int n = 0;
        for (NameList *l = ids; l; l = l->next) {
            int k = 0;
            while (k < f->n && strcmp(f->fields[k], l->name)) k++;
            if (k == f->n) {
                Type *t; int i;
                if (strcmp(l->name, "pi") && strcmp(l->name, "tau") && strcmp(l->name, "e") && strcmp(l->name, "i") && !find_variant(l->name, &t, &i))
                    error_at(s->pos, "%s has no field called '%s'; a bond in a struct can only use its own fields", d->name, l->name);
                continue;
            }
            v[n] = xalloc(sizeof(Sym));
            *v[n] = (Sym){.kind = Y_CELL, .name = f->fields[k], .t = resolve(f->types[k], false)};
            index[n++] = ci32(k);
        }
        if (!n) error_at(s->pos, "this bond doesn't use any field");
        V a[11] = {ci32(id)};
        compile_bond(s, v, n, a + 2);
        a[1] = LLVMAddGlobal(M, LLVMArrayType2(i32, (unsigned)n), "fields");
        LLVMSetInitializer(a[1], LLVMConstArray2(i32, index, (unsigned)n));
        LLVMSetLinkage(a[1], LLVMInternalLinkage);
        call_rt("dn_type_bond", 11, a);
    }
}

// ---------- time, reasons and imagined futures ----------
static void gen_flow(Stmt *s) {
    V dt = as(s->a, &REAL);
    int n = 0;
    Sym *from[] = {cx.scope, globals};
    for (int i = 0; i < 2; i++) for (Sym *y = from[i]; y; y = y->next) n += y->flows;
    if (!n) error_at(s->pos, "nothing here moves with time; first say how something changes, for example: bond x' == speed");
    V arr = alloca_(LLVMArrayType2(ptr, (unsigned)n));
    int k = 0;
    for (int i = 0; i < 2; i++) for (Sym *y = from[i]; y; y = y->next) if (y->flows) LLVMBuildStore(B, y->v, offset(arr, 8L * k++));
    RT("dn_flow", arr, ci32(n), dt);
}
static void gen_why(Stmt *s) {
    for (int i = 0; i < s->n; i++) {
        Sym *y = lookup(s->names[i]);
        if (!y) error_at(s->npos[i], "I don't know '%s'", s->names[i]);
        if (y->kind != Y_CELL) error_at(s->npos[i], "why explains variables declared with var, but %s never changes", s->names[i]);
        RT("dn_why", y->v);
    }
}
typedef struct Imagined { V future; struct Imagined *outer; } Imagined;
static void leave_futures(Imagined *until) { for (Imagined *f = cx.imagined; f != until; f = f->outer) RT("dn_imagine_end", f->future); }
// Names the block may change, and whether it calls functions that may change any global.
static void changed_in(Expr *e, NameList **l, bool *calls) {
    if (!e) return;
    if (e->kind == E_CALL) {
        if (e->a->kind == E_FIELD && (!strcmp(e->a->s, "push") || !strcmp(e->a->s, "pop") || !strcmp(e->a->s, "remove"))) {
            Expr *r = e->a->a;
            while (r->kind == E_INDEX || r->kind == E_FIELD) r = r->a;
            if (r->kind == E_ID) collect_ids(r, l);
        } else if (e->a->s) { Func *f = find_func(e->a->s); *calls |= f && f->kind == F_FN; }
        for (int i = 0; i < e->n; i++) if (e->args[i]->kind == E_ID) { Func *f = find_func(e->args[i]->s); *calls |= f && f->kind == F_FN; }
    }
    changed_in(e->a, l, calls); changed_in(e->b, l, calls); changed_in(e->c, l, calls);
    for (int i = 0; i < e->n; i++) changed_in(e->args[i], l, calls);
}
static void changed_by(Stmt *s, NameList **l, bool *calls) {
    if (!s) return;
    if (s->kind == S_SET) { Expr *r = s->a; while (r->kind == E_INDEX || r->kind == E_FIELD) r = r->a; if (r->kind == E_ID) collect_ids(r, l); }
    changed_in(s->a, l, calls); changed_in(s->b, l, calls);
    changed_by(s->body, l, calls); changed_by(s->other, l, calls);
    for (int i = 0; i < s->nlist; i++) changed_by(s->list[i], l, calls);
}
static void gen_block(Stmt *b);
static void gen_imagine(Stmt *s) {
    NameList *names = NULL; bool calls = false;
    changed_by(s->body, &names, &calls);
    Sym *from[] = {cx.scope, globals}, **save = NULL;
    int n = 0;
    for (int round = 0; round < 2; round++) {
        if (round) save = xalloc(sizeof(Sym *) * (size_t)n);
        n = 0;
        for (int i = 0; i < 2; i++) for (Sym *y = from[i]; y; y = y->next) {
            // a change to one bonded variable can reach others, so all of those are kept
            if (y->kind == Y_VALUE || y->constant || (y->kind == Y_MEM && !(i && calls) && !in_list(names, y->name))) continue;
            if (round) save[n] = y;
            n++;
        }
    }
    V f = RT("dn_imagine", ci32(n), cb(s->other != NULL));
    for (int i = 0; i < n; i++) if (save[i]->kind == Y_CELL) RT("dn_imagine_cell", f, save[i]->v); else RT("dn_imagine_var", f, save[i]->v, cstr(save[i]->t->desc));
    RT("dn_imagine_go", f);
    BB failed = NULL, end = block("back");
    if (s->other) {
        LT ft = LLVMFunctionType(i32, &ptr, 1, false);
        V sj = LLVMGetNamedFunction(M, "_setjmp");
        if (!sj) sj = LLVMAddFunction(M, "_setjmp", ft);
        LLVMAttributeRef twice = LLVMCreateEnumAttribute(C, LLVMGetEnumAttributeKindForName("returns_twice", 13), 0);
        LLVMAddAttributeAtIndex(sj, (LLVMAttributeIndex)LLVMAttributeFunctionIndex, twice);
        V r = LLVMBuildCall2(B, LLVMGlobalGetValueType(sj), sj, &f, 1, "");
        LLVMAddCallSiteAttribute(r, (LLVMAttributeIndex)LLVMAttributeFunctionIndex, twice);
        // Keep rbp out of use for values: setjmp stores it scrambled, where the garbage collector can't see it.
        LLVMAddTargetDependentFunctionAttr(cx.fn, "frame-pointer", "all");
        BB body = block("imagine"); failed = block("failed");
        LLVMBuildCondBr(B, LLVMBuildICmp(B, LLVMIntEQ, r, ci32(0), ""), body, failed);
        at(body);
    }
    Imagined im = {f, cx.imagined};
    cx.imagined = &im;
    gen_block(s->body);
    cx.imagined = im.outer;
    RT("dn_imagine_end", f);
    LLVMBuildBr(B, end);
    if (failed) { at(failed); RT("dn_imagine_undo", f); gen_block(s->other); LLVMBuildBr(B, end); }
    at(end);
}

// ---------- statements ----------
static void gen_stmt(Stmt *s);
static void gen_block(Stmt *b) {
    int old = cx.block; Sym *scope = cx.scope;
    cx.block = next_block++;
    for (int i = 0; i < b->nlist; i++) gen_stmt(b->list[i]);
    cx.block = old; cx.scope = scope;
}
static Sym *new_var(Stmt *s, int i, Type *t, V init) {    // init: the value, which it may keep; or NULL
    bool cell = s->remember || in_list(cx.bonded, s->names[i]);
    V mem = storage(t, cell, s->names[i]);
    Sym *y = declare(s->names[i], t, cell ? Y_CELL : Y_MEM, mem, false, s->npos[i]);
    y->remember = s->remember;
    if (cell) {
        RT("dn_cell_init", mem, cstr(y->name), cb(s->remember), ci(s->limit), cstr(t->desc));
        if (init) RT("dn_cell_set", mem, slot_of(init), LLVMConstNull(ptr), ci32(0));
    } else LLVMBuildStore(B, init ? init : is_ref(t) ? RT("dn_zero_ref", cstr(t->desc)) : zero(t), mem);
    return y;
}
static void gen_var(Stmt *s) {
    Type *t = s->type ? resolve(s->type, false) : NULL;
    Val v = {0};
    if (s->a) {
        v = value(s->a, t);
        if (!t) t = v.t;
        if (t->k == K_EMPTY) error_at(s->a->pos, "I can't tell what goes in this empty list; write for example: var %s: [num] = []", s->names[0]);
        v = (Val){t, coerce(v, t, s->a->pos)};
    }
    for (int i = 0; i < s->n; i++) new_var(s, i, t, s->a ? (i ? copy_val(v.v, t) : own(v.v, t, s->a)) : NULL);
}
static V table_of(LT t, V *items, int n) {    // a constant array
    V g = LLVMAddGlobal(M, LLVMArrayType2(t, (unsigned)n), "table");
    LLVMSetInitializer(g, LLVMConstArray2(t, items, (unsigned)n));
    LLVMSetLinkage(g, LLVMInternalLinkage);
    return g;
}
static bool is_color(const char *n) { Sym *y = lookup(n); return y && (y->t->k == K_COLOR || y->t->k == K_TEXT); }
static void gen_art(Stmt *s) {    // art heart 8 by 7 { rows of pixels }
    Drawing *d = read_drawing(s->text, s->pos, is_color);
    LT i16 = LLVMInt16TypeInContext(C);
    Sym **v = xalloc(sizeof(Sym *) * (size_t)(d->n + 1));      // the art, and the colors it follows
    int nv = 1;
    V *names = xalloc(sizeof(V) * (size_t)(d->n + 1)), *dots = xalloc(sizeof(V) * (size_t)(d->w * d->h + 1)), colors = alloca_(LLVMArrayType2(tnum, (unsigned)d->n + 1));
    for (int i = 0; i < d->n; i++) {
        const char *n = d->names[i];
        Sym *y = lookup(n);
        Color4 c;
        V c_;
        if (y && y->t->k != K_COLOR && y->t->k != K_TEXT) error_at(d->npos[i], "%s is %s, not a color", n, y->t->name);
        if (y && y->kind == Y_CELL && here(y)) {     // the art follows it, so it may get its value later
            v[nv++] = y;
            c_ = LLVMBuildSelect(B, LLVMBuildICmp(B, LLVMIntEQ, load(i8, offset(y->v, 16)), LLVMConstInt(i8, 0, false), ""), num_const(0, 0),
                y->t->k == K_COLOR ? load(tnum, y->v) : num_const(0, 0), "");
        } else if (y) c_ = coerce((Val){y->t, read_sym(y)}, &COLOR, d->npos[i]);
        else if (color_named(n, &c)) c_ = color_const(c);      // red, blue, ...
        else error_at(d->npos[i], "I don't know the color '%s'; create it first, for example: var %s: color = \"red\"", n, n);
        LLVMBuildStore(B, c_, offset(colors, 16L * i));
        names[i] = cstr(n);
    }
    for (int i = 0; i < d->w * d->h; i++) dots[i] = LLVMConstInt(i16, d->dots[i], false);
    V w = s->a ? as_int(s->a) : ci(-1), h = s->b ? as_int(s->b) : ci(-1);
    if (s->a && d->w && LLVMIsConstant(w) && LLVMIsConstant(h) && (d->w > LLVMConstIntGetSExtValue(w) || d->h > LLVMConstIntGetSExtValue(h)))
        error_at(s->pos, "this drawing is %d by %d pixels, which doesn't fit in %ld by %ld", d->w, d->h, (long)LLVMConstIntGetSExtValue(w), (long)LLVMConstIntGetSExtValue(h));
    v[0] = new_var(s, 0, &ART, RT("dn_art_make", w, h, table_of(i16, dots, d->w * d->h), ci(d->w | (long)d->h << 32), colors, table_of(ptr, names, d->n)));
    if (nv > 1) RT("dn_picture", bond_cells(v, nv), ci32(nv), ci32(INKS), LLVMConstNull(ptr), ci32(s->pos.line), cstr(fmt_str("%s and its colors", s->names[0])));
}
static void gen_paint(Stmt *s) {  // heart[x, y] = color
    if (s->n) error_at(s->pos, "'keeping' only makes sense for a variable or a field in a bond");
    Expr *e = s->a;
    Val v = s->op ? arith(s->op, value(e, NULL), value(s->b, NULL), e->pos) : value(s->b, &COLOR);
    Place p = open_place(e->a, false);
    if (p.t->k != K_ART) error_at(e->pos, "items of %s can't be changed", p.t->name);
    V c = coerce(v, &COLOR, s->b->pos), x = as_int(e->b), y = as_int(e->c);
    RT("dn_art_put", load(ptr, p.addr), x, y, c, s->op ? ci32(0) : ink_for(e->a, s->b));
    close_place(p, NULL, 0, 0);
}
static void gen_set(Stmt *s) {
    Sym *root = root_of(s->a);
    if (s->a->kind == E_INDEX && s->a->c) { gen_paint(s); return; }
    V keep = NULL; long fields = 0;
    Expr *t_ = s->a;
    if (s->n && t_->kind != E_ID) {    // c.V = 20 keeping R: names of fields
        if (t_->kind != E_FIELD) error_at(s->pos, "'keeping' only makes sense for a variable or a field in a bond");
        Expr *dead = t_->a;
        BB cur = LLVMGetInsertBlock(B), tmp = block("typeof");     // only its type is needed
        at(tmp);
        Type *st = value(dead, NULL).t;
        LLVMBuildUnreachable(B);
        at(cur);
        if (!bonded_struct(st)) error_at(s->pos, "'keeping' only makes sense for a variable or a field in a bond");
        for (int i = 0; i < s->n; i++) {
            if (!strcmp(s->names[i], t_->s)) error_at(s->npos[i], "%s is the field being changed, so it can't also stay the same", s->names[i]);
            fields |= 1l << field_index(st, s->names[i], s->npos[i]);
        }
    } else if (s->n) {
        if (root->kind != Y_CELL) error_at(s->pos, "'keeping' only makes sense for a variable or a field in a bond");
        keep = alloca_(LLVMArrayType2(ptr, (unsigned)s->n));
        for (int i = 0; i < s->n; i++) {
            Sym *k = lookup(s->names[i]);
            if (!k || k->kind != Y_CELL) error_at(s->npos[i], "%s isn't a variable in a bond", s->names[i]);
            if (k == root) error_at(s->npos[i], "%s is the variable being changed, so it can't also stay the same", s->names[i]);
            LLVMBuildStore(B, k->v, offset(keep, 8L * i));
        }
    }
    Type *hint = s->a->kind == E_ID ? root->t : NULL;
    if (s->a->kind == E_INDEX && s->a->a->kind == E_ID && (root->t->k == K_LIST || root->t->k == K_MAP)) hint = root->t->elem;
    if (s->a->kind == E_FIELD && s->a->a->kind == E_ID && root->t->k == K_STRUCT) hint = resolve(root->t->def->v[0].types[field_index(root->t, s->a->s, s->a->pos)], false);
    Val v = s->op ? arith(s->op, value(s->a, NULL), value(s->b, NULL), s->a->pos) : value(s->b, hint);
    Place p = open_place(s->a, true);
    V x = coerce(v, p.t, s->b->pos);
    LLVMBuildStore(B, s->op ? x : own(x, p.t, s->b), p.addr);
    close_place(p, keep, keep ? s->n : 0, fields);
}
static void gen_for(Stmt *s) {
    if (s->n > 1) error_at(s->npos[1], "for uses one variable");
    BB loop = block("for"), body = block("forbody"), next = block("fornext"), end = block("forend");
    bool range = s->a->kind == E_RANGE;
    V lo = ci(0), hi, data = NULL; Val l = {0};
    if (range) { lo = as_int(s->a->a); hi = as_int(s->a->b); if (!s->a->op) hi = LLVMBuildAdd(B, hi, ci(1), ""); }
    else {
        l = value(s->a, NULL);
        if (l.t->k == K_MAP) l = (Val){list_of(l.t->key), RT("dn_map_keys", l.v, cstr(l.t->desc))};
        if (l.t->k == K_TEXT) l = (Val){list_of(&TEXT), RT("dn_text_split", l.v, cstr(""))};
        if (l.t->k != K_LIST) error_at(s->a->pos, "for goes through a list, map, text or a range like 1..10, but this is %s", l.t->name);
        hi = load(i64, l.v); data = load(ptr, offset(l.v, 16));
    }
    V i = alloca_(i64);
    LLVMBuildStore(B, lo, i);
    LLVMBuildBr(B, loop); at(loop);
    V iv = load(i64, i);
    LLVMBuildCondBr(B, LLVMBuildICmp(B, LLVMIntSLT, iv, hi, ""), body, end);
    at(body);
    Sym *scope = cx.scope; int old = cx.block; BB ob = cx.brk, oc = cx.cont;
    Imagined *oi = cx.outside;
    cx.block = next_block++; cx.brk = end; cx.cont = next; cx.outside = cx.imagined;
    V x;
    if (range) x = int_num(iv);
    else { V o = LLVMBuildMul(B, iv, ci(stride(l.t->elem)), ""); x = load(l.t->elem->ll, LLVMBuildGEP2(B, i8, data, &o, 1, "")); }
    declare(s->names[0], range ? &NUM : l.t->elem, Y_VALUE, x, true, s->npos[0]);
    gen_block(s->body);
    cx.scope = scope; cx.block = old; cx.brk = ob; cx.cont = oc; cx.outside = oi;
    LLVMBuildBr(B, next); at(next);
    LLVMBuildStore(B, LLVMBuildAdd(B, load(i64, i), ci(1), ""), i);
    LLVMBuildBr(B, loop);
    at(end);
}
static void gen_stmt(Stmt *s) {
    set_line(s->pos);
    switch (s->kind) {
        case S_VAR: gen_var(s); break;
        case S_ART: gen_art(s); break;
        case S_LET: {
            Type *t = s->type ? resolve(s->type, false) : NULL;
            Val v = value(s->a, t);
            if (!t) t = v.t;
            if (t->k == K_EMPTY) error_at(s->a->pos, "I can't tell what goes in this empty list");
            V x = own(coerce(v, t, s->a->pos), t, s->a), mem = storage(t, false, s->names[0]);
            LLVMBuildStore(B, x, mem);
            declare(s->names[0], t, Y_MEM, mem, true, s->npos[0]);
            break;
        }
        case S_BOND: for (; s; s = s->other) gen_bond(s); break;
        case S_FLOW: gen_flow(s); break;
        case S_WHY: gen_why(s); break;
        case S_IMAGINE: gen_imagine(s); break;
        case S_KEEP:
            if (!cx.imagined) error_at(s->pos, "keep only works inside imagine");
            RT("dn_keep", cx.imagined->future);
            break;
        case S_SET: gen_set(s); break;
        case S_IF: {
            V c = as(s->a, &BOOL);
            BB yes = block("then"), no = block("else"), end = block("end");
            LLVMBuildCondBr(B, c, yes, no);
            at(yes); gen_block(s->body); LLVMBuildBr(B, end);
            at(no);
            if (s->other) { if (s->other->kind == S_IF) gen_stmt(s->other); else gen_block(s->other); }
            LLVMBuildBr(B, end);
            at(end);
            break;
        }
        case S_WHILE: case S_REPEAT: {
            BB test = block("test"), body = block("loop"), end = block("end"), ob = cx.brk, oc = cx.cont;
            Imagined *oi = cx.outside;
            LLVMBuildBr(B, s->kind == S_WHILE ? test : body);
            if (s->kind == S_WHILE) { at(test); set_line(s->pos); V c = as(s->a, &BOOL); LLVMBuildCondBr(B, c, body, end); }
            at(body);
            cx.brk = end; cx.cont = test; cx.outside = cx.imagined;
            Sym *scope = cx.scope; int old = cx.block;
            cx.block = next_block++;
            for (int i = 0; i < s->body->nlist; i++) gen_stmt(s->body->list[i]);
            LLVMBuildBr(B, test);
            if (s->kind == S_REPEAT) { at(test); V c = as(s->a, &BOOL); LLVMBuildCondBr(B, c, end, body); }
            cx.scope = scope; cx.block = old; cx.brk = ob; cx.cont = oc; cx.outside = oi;
            at(end);
            break;
        }
        case S_FOR: gen_for(s); break;
        case S_RETURN: {
            if (cx.top) error_at(s->pos, "return only works inside a function");
            if (cx.ret->k == K_NONE) { if (s->a) error_at(s->a->pos, "this function doesn't return anything; add -> type after its parameters"); leave_futures(NULL); LLVMBuildRetVoid(B); }
            else {
                if (!s->a) error_at(s->pos, "this function must return %s", cx.ret->name);
                V r = own(as(s->a, cx.ret), cx.ret, s->a);
                leave_futures(NULL);
                LLVMBuildRet(B, r);
            }
            at(block("dead"));
            break;
        }
        case S_BREAK: case S_CONTINUE:
            if (!cx.brk) error_at(s->pos, "%s only works inside a loop", s->kind == S_BREAK ? "break" : "continue");
            leave_futures(cx.outside);
            LLVMBuildBr(B, s->kind == S_BREAK ? cx.brk : cx.cont);
            at(block("dead"));
            break;
        case S_REWIND: {
            V n = s->a ? as_int(s->a) : ci(1);
            V arr = alloca_(LLVMArrayType2(ptr, (unsigned)s->n));
            for (int i = 0; i < s->n; i++) {
                Expr id = {.kind = E_ID, .s = s->names[i], .pos = s->npos[i]};
                LLVMBuildStore(B, cell_of(&id, "rewind")->v, offset(arr, 8L * i));
            }
            RT("dn_rewind", arr, ci32(s->n), n);
            break;
        }
        case S_EXPR:
            if (s->a->kind != E_CALL) error_at(s->a->pos, "this value isn't used; did you mean print(...) or an assignment with = ?");
            gen(s->a, NULL);
            break;
        case S_BLOCK: gen_block(s); break;
        case S_MATCH: gen_match(s->a, s->arms, s->nlist, NULL, s->list, NULL, s->pos); break;
    }
}

// ---------- purity: divide halves may run at the same time ----------
static Pos bad_pos; static const char *bad_why;
static bool pure_func(Func *f);
static NameList *pure_locals;
static bool changes_local(Expr *e, NameList *l);
static const char *impure_fns[] = {"print", "input", "random", "read_file", "write_file", "append_file", "plot", "show", "save", NULL};
static bool impure(Pos p, const char *why) { bad_pos = p; bad_why = why; return false; }
static bool pure_expr(Expr *e) {
    if (!e) return true;
    if (e->kind == E_CALL) {
        bool method = e->a->kind == E_FIELD;
        if (method && e->a->a->kind == E_ID && is_game(e->a->a->s) && !in_list(pure_locals, e->a->a->s)) return impure(e->pos, "uses the game window or sound");
        if (method && (!strcmp(e->a->s, "push") || !strcmp(e->a->s, "pop") || !strcmp(e->a->s, "remove"))) {
            if (!changes_local(e->a->a, pure_locals)) return impure(e->pos, "changes a shared variable");
        } else {
            const char *n = e->a->s;
            Func *f = find_func(n);
            if (f && !pure_func(f)) return false;
            for (int i = 0; !f && impure_fns[i]; i++) if (!strcmp(n, impure_fns[i])) return impure(e->pos, fmt_str("uses %s", n));
            for (int i = 0; i < e->n; i++) if (e->args[i]->kind == E_ID && (f = find_func(e->args[i]->s)) && !pure_func(f)) return false;
        }
    }
    if (!pure_expr(e->a) || !pure_expr(e->b) || !pure_expr(e->c)) return false;
    for (int i = 0; i < e->n; i++) if (!pure_expr(e->args[i])) return false;
    return true;
}
static void local_names(Stmt *s, NameList **l) {
    if (!s) return;
    if (s->kind == S_VAR || s->kind == S_ART) for (int i = 0; i < s->n; i++) { NameList *n = xalloc(sizeof *n); n->name = s->names[i]; n->next = *l; *l = n; }
    local_names(s->body, l); local_names(s->other, l);
    for (int i = 0; i < s->nlist; i++) local_names(s->list[i], l);
}
static bool changes_local(Expr *e, NameList *l) { while (e->kind == E_INDEX || e->kind == E_FIELD) e = e->a; return e->kind != E_ID || in_list(l, e->s); }
static bool pure_stmt(Stmt *s, NameList *l) {
    if (!s) return true;
    if (s->kind == S_BOND || s->kind == S_REWIND || s->kind == S_FLOW || s->kind == S_WHY || s->kind == S_IMAGINE || s->remember) return impure(s->pos, "uses bonds or memory");
    if (s->kind == S_ART) return impure(s->pos, "draws living art; use art(width, height) here");
    if (s->kind == S_SET && !changes_local(s->a, l)) return impure(s->pos, "changes a shared variable");
    if (!pure_expr(s->a) || !pure_expr(s->b) || !pure_stmt(s->body, l) || !pure_stmt(s->other, l)) return false;
    for (int i = 0; i < s->nlist; i++) if (!pure_stmt(s->list[i], l)) return false;
    return true;
}
static bool pure_func(Func *f) {
    if (f->pure == 1 || f->pure == 2) return true;   // 1: already being checked further up
    if (f->pure == 3) return impure(f->pos, "prints, reads input, or changes shared variables");
    f->pure = 1;
    NameList *l = NULL;
    Stmt *b[] = {f->body, f->none, f->one, f->two};
    bool ok = pure_expr(f->expr);
    for (int i = 0; i < 4; i++) local_names(b[i], &l);
    NameList *outer = pure_locals;
    pure_locals = l;
    for (int i = 0; i < 4 && ok; i++) ok = pure_stmt(b[i], l);
    pure_locals = outer;
    f->pure = ok ? 2 : 3;
    return ok;
}

// ---------- functions ----------
static LT fn_type(Func *f, Type *ret, bool depth) {
    LT *p = xalloc(sizeof(LT) * (size_t)(f->n + 1));
    for (int i = 0; i < f->n; i++) p[i] = resolve(f->ptypes[i], f->kind == F_EXTERN)->ll;
    if (depth) p[f->n] = i32;
    return LLVMFunctionType(ret->ll, p, (unsigned)f->n + depth, false);
}
static void finish_body(Func *f) {
    if (cx.ret->k == K_NONE) LLVMBuildRetVoid(B);
    else {
        RT("dn_fail_msg", cstr(fmt_str("%s ended without returning a value", f->name)));
        LLVMBuildUnreachable(B);
    }
}
static void bind_params(Func *f, V fn) {
    for (int i = 0; i < f->n; i++) declare(f->params[i], resolve(f->ptypes[i], false), Y_VALUE, LLVMGetParam(fn, (unsigned)i), true, f->pos);
}
static void gen_fn(Func *f) {
    V fn = user_fn(f);
    Ctx old = enter(fn, ((Inst *)f->cg)->ret);
    cx.lines = true;
    find_bonded(f->body, &cx.bonded);
    bind_params(f, fn);
    gen_block(f->body);
    finish_body(f);
    leave(old);
}
static void gen_divide(Func *f) {
    Inst *in = f->cg;
    Type *lt = resolve(f->ptypes[0], false), *ret = in->ret, *el = lt->elem;
    if (!pure_func(f)) error_at(bad_pos, "divide %s can't be used like this: its halves may run at the same time, but this %s", f->name, bad_why);
    V impl = LLVMAddFunction(M, fmt_str("d_%s", f->name), fn_type(f, ret, true));
    LT impl_t = LLVMGlobalGetValueType(impl);
    unsigned n = (unsigned)f->n;
    V *a = xalloc(sizeof(V) * (n + 1));

    Ctx old = enter(in->fn, ret);   // public entry
    for (unsigned i = 0; i < n; i++) a[i] = LLVMGetParam(in->fn, i);
    a[n] = call_rt("dn_par_depth", 0, NULL);
    LLVMBuildRet(B, LLVMBuildCall2(B, impl_t, impl, a, n + 1, ""));
    leave(old);

    // job = { result, parameters..., depth }
    LT *jf = xalloc(sizeof(LT) * (n + 2));
    jf[0] = ret->ll;
    LLVMGetParamTypes(impl_t, jf + 1);
    LT job = LLVMStructTypeInContext(C, jf, n + 2, false);
    V thunk = LLVMAddFunction(M, "job", LLVMFunctionType(tvoid, &ptr, 1, false));
    old = enter(thunk, &NONE);
    V jp = LLVMGetParam(thunk, 0);
    for (unsigned i = 0; i <= n; i++) a[i] = load(jf[i + 1], LLVMBuildStructGEP2(B, job, jp, i + 1, ""));
    LLVMBuildStore(B, LLVMBuildCall2(B, impl_t, impl, a, n + 1, ""), LLVMBuildStructGEP2(B, job, jp, 0, ""));
    LLVMBuildRetVoid(B);
    leave(old);

    old = enter(impl, ret);
    V list = LLVMGetParam(impl, 0), depth = LLVMGetParam(impl, n), len = load(i64, list), data = load(ptr, offset(list, 16));
    BB none = block("none"), one = block("one"), two = block("two"), seq = block("seq"), par = block("par"), both = block("both");
    V sw = LLVMBuildSwitch(B, len, two, 2);
    LLVMAddCase(sw, ci(0), none); LLVMAddCase(sw, ci(1), one);
    bind_params(f, impl);
    Sym *scope = cx.scope;
    at(none);
    if (f->none) gen_block(f->none);
    else { RT("dn_fail_msg", cstr(fmt_str("%s was given an empty list and has no 'none' case", f->name))); LLVMBuildUnreachable(B); at(block("dead")); }
    finish_body(f);
    at(one);
    cx.block = next_block++;
    declare(f->onev, el, Y_VALUE, load(el->ll, data), true, f->pos);
    gen_block(f->one); finish_body(f);
    cx.scope = scope;

    at(two);
    V half = LLVMBuildLShr(B, len, ci(1), ""), rest = LLVMBuildSub(B, len, half, ""), off = LLVMBuildMul(B, half, ci(stride(el)), "");
    V part_[2] = {alloca_(tlist), alloca_(tlist)}, jobs[2] = {alloca_(job), alloca_(job)};
    V lens[2] = {half, rest}, datas[2] = {data, LLVMBuildGEP2(B, i8, data, &off, 1, "")};
    for (int i = 0; i < 2; i++) {
        LLVMBuildStore(B, lens[i], part_[i]); LLVMBuildStore(B, lens[i], offset(part_[i], 8)); LLVMBuildStore(B, datas[i], offset(part_[i], 16));
    }
    V go = LLVMBuildAnd(B, LLVMBuildICmp(B, LLVMIntSGT, depth, ci32(0), ""), LLVMBuildICmp(B, LLVMIntSGE, len, ci(512), ""), "");
    LLVMBuildCondBr(B, go, par, seq);
    V res[2][2];
    for (unsigned i = 1; i < n; i++) a[i] = LLVMGetParam(impl, i);
    at(seq);
    a[n] = ci32(0);
    for (int i = 0; i < 2; i++) { a[0] = part_[i]; res[0][i] = LLVMBuildCall2(B, impl_t, impl, a, n + 1, ""); }
    LLVMBuildBr(B, both);
    at(par);
    a[n] = LLVMBuildSub(B, depth, ci32(1), "");
    for (int i = 0; i < 2; i++) { a[0] = part_[i]; for (unsigned j = 0; j <= n; j++) LLVMBuildStore(B, a[j], LLVMBuildStructGEP2(B, job, jobs[i], j + 1, "")); }
    RT("dn_parallel", thunk, jobs[0], jobs[1]);
    for (int i = 0; i < 2; i++) res[1][i] = load(ret->ll, jobs[i]);
    LLVMBuildBr(B, both);
    at(both);
    V r[2];
    for (int i = 0; i < 2; i++) { r[i] = LLVMBuildPhi(B, ret->ll, ""); LLVMAddIncoming(r[i], (V[]){res[0][i], res[1][i]}, (BB[]){seq, par}, 2); }
    cx.block = next_block++;
    declare(f->lv, ret, Y_VALUE, r[0], true, f->pos);
    declare(f->rv, ret, Y_VALUE, r[1], true, f->pos);
    gen_block(f->two); finish_body(f);
    leave(old);
}

// ---------- structs and enums ----------
static void check_default(TypeDef *d, TypeDef *start, int depth) {   // a default value must be finite
    if (depth && d == start) error_at(start->pos, "%s contains itself directly, so it could never end; put it in a list, or use an enum whose first variant doesn't contain it", start->name);
    if (depth > 100) return;
    for (int i = 0; i < d->v[0].n; i++) { Type *t = resolve(d->v[0].types[i], false); if (t->k == K_STRUCT) check_default(t->def, start, depth + 1); }
}
static void setup_defs(void) {
    static const char *taken[] = {"num", "real", "complex", "bool", "text", "vec2", "vec", "mat", "color", "art", NULL};
    int id = 0;
    for (TypeDef *d = prog->types; d; d = d->next) {
        for (int i = 0; taken[i]; i++) if (!strcmp(d->name, taken[i])) error_at(d->pos, "%s is already a DeniC type", d->name);
        Type *t = xalloc(sizeof *t);
        *t = (Type){.k = K_STRUCT, .name = d->name, .desc = fmt_str("s%d", id++), .ll = ptr, .def = d};
        d->cg = t;
    }
    for (TypeDef *d = prog->types; d; d = d->next) for (int i = 0; i < d->n; i++) {
        VariantDef *v = &d->v[i];
        Func *f = find_func(v->name);
        if (f) error_at(f->pos, "%s is already the name of a struct or variant", v->name);
        for (TypeDef *o = prog->types; o; o = o->next) for (int k = 0; k < o->n; k++)
            if (&o->v[k] != v && !strcmp(o->v[k].name, v->name)) error_at(v->pos.line > o->v[k].pos.line ? v->pos : o->v[k].pos, "%s is already the name of a struct or variant", v->name);
        for (int k = 0; k < v->n; k++) resolve(v->types[k], false);
    }
    for (TypeDef *d = prog->types; d; d = d->next) check_default(d, d, 0);
}
static void register_types(void) {   // tell the runtime how values look, before anything else runs
    BB cur = LLVMGetInsertBlock(B);
    LLVMPositionBuilderAtEnd(B, LLVMGetEntryBasicBlock(cx.fn));
    int id = 0;
    for (TypeDef *d = prog->types; d; d = d->next, id++) for (int i = 0; i < d->n; i++) {
        VariantDef *v = &d->v[i];
        RT("dn_type_add", ci32(id), cstr(v->name), LLVMConstNull(ptr), LLVMConstNull(ptr));
        for (int k = 0; k < v->n; k++) RT("dn_type_add", ci32(id), cstr(v->name), cstr(v->fields[k]), cstr(resolve(v->types[k], false)->desc));
    }
    id = 0;
    for (TypeDef *d = prog->types; d; d = d->next, id++) register_bonds(d, id);
    LLVMPositionBuilderAtEnd(B, cur);
}

// ---------- driver ----------
static void setup_types(void) {
    i1 = LLVMInt1TypeInContext(C); i8 = LLVMInt8TypeInContext(C); i32 = LLVMInt32TypeInContext(C); i64 = LLVMInt64TypeInContext(C);
    f64 = LLVMDoubleTypeInContext(C); ptr = LLVMPointerTypeInContext(C, 0); tvoid = LLVMVoidTypeInContext(C);
    tnum = LLVMStructTypeInContext(C, (LT[]){i64, i64}, 2, false);
    tvec2 = LLVMStructTypeInContext(C, (LT[]){f64, f64}, 2, false);
    tlist = LLVMStructTypeInContext(C, (LT[]){i64, i64, ptr}, 3, false);
    tcell = LLVMArrayType2(i64, 32);
    NONE.ll = tvoid; NUM.ll = tnum; REAL.ll = f64; BOOL.ll = i1; TEXT.ll = ptr; VEC2.ll = tvec2; MAT.ll = ptr; EMPTY.ll = ptr;
    COMPLEX.ll = tvec2; COLOR.ll = tnum; ART.ll = ptr; CINT.ll = i32; CFLOAT.ll = LLVMFloatTypeInContext(C);
}
static void check_llvm(LLVMBool bad, char *msg, const char *what) { if (bad) { fprintf(stderr, "denic: %s: %s\n", what, msg); exit(1); } }

LinkInfo codegen(Program *p, const char *runtime_bc, const char *obj, const char *ir) {
    char *msg = NULL;
    C = LLVMContextCreate();
    LLVMMemoryBufferRef buf;
    check_llvm(LLVMCreateMemoryBufferWithContentsOfFile(runtime_bc, &buf, &msg), msg, "can't read the runtime");
    check_llvm(LLVMParseIRInContext(C, buf, &M, &msg), msg, "can't load the runtime");
    B = LLVMCreateBuilderInContext(C);
    setup_types();
    dn_line = LLVMGetNamedGlobal(M, "dn_line");
    prog = p;
    setup_defs();

    for (Func *f = p->funcs; f; f = f->next) {
        if (f->kind == F_MATH) continue;
        Inst *in = xalloc(sizeof *in);
        in->ret = resolve(f->ret, f->kind == F_EXTERN); in->done = true;
        in->fn = f->kind == F_EXTERN ? LLVMGetNamedFunction(M, f->name) : NULL;
        if (in->fn && LLVMGlobalGetValueType(in->fn) != fn_type(f, in->ret, false)) error_at(f->pos, "this doesn't match how DeniC already uses %s", f->name);
        if (!in->fn) in->fn = LLVMAddFunction(M, f->kind == F_EXTERN ? f->name : fmt_str("u_%s", f->name), fn_type(f, in->ret, false));
        f->cg = in;
        if (f->kind == F_EXTERN && info.nlibs < 32) info.libs[info.nlibs++] = f->lib;
    }
    V top = LLVMGetNamedFunction(M, "denic_main");
    Ctx old = enter(top, &NONE);
    cx.top = cx.lines = true; cx.block = 0;
    register_types();
    find_bonded(p->top, &cx.bonded);
    for (Func *f = p->funcs; f; f = f->next) find_why(f->body, &cx.bonded);
    for (int i = 0; i < p->top->nlist; i++) gen_stmt(p->top->list[i]);
    Func *m = find_func("main");
    if (m && m->kind == F_FN) {
        if (m->n) error_at(m->pos, "main takes no parameters");
        LLVMBuildCall2(B, LLVMGlobalGetValueType(user_fn(m)), user_fn(m), NULL, 0, "");
    }
    LLVMBuildRetVoid(B);
    leave(old);
    for (Func *f = p->funcs; f; f = f->next) {
        if (f->kind == F_FN) gen_fn(f);
        if (f->kind == F_DIVIDE) gen_divide(f);
    }
    for (V f = LLVMGetFirstFunction(M); f; f = LLVMGetNextFunction(f)) {
        size_t n;
        if (!LLVMIsDeclaration(f) && strcmp(LLVMGetValueName2(f, &n), "main")) LLVMSetLinkage(f, LLVMInternalLinkage);
    }
    check_llvm(LLVMVerifyModule(M, LLVMReturnStatusAction, &msg), msg, "internal error (please report this program)");

    LLVMInitializeNativeTarget(); LLVMInitializeNativeAsmPrinter();
    char *triple = LLVMGetDefaultTargetTriple();
    LLVMTargetRef target;
    check_llvm(LLVMGetTargetFromTriple(triple, &target, &msg), msg, "no target");
    LLVMTargetMachineRef tm = LLVMCreateTargetMachine(target, triple, "generic", "", LLVMCodeGenLevelDefault, LLVMRelocPIC, LLVMCodeModelDefault);
    LLVMPassBuilderOptionsRef opt = LLVMCreatePassBuilderOptions();
    LLVMErrorRef err = LLVMRunPasses(M, "default<O2>", tm, opt);
    if (err) { fprintf(stderr, "denic: %s\n", LLVMGetErrorMessage(err)); exit(1); }
    if (ir) check_llvm(LLVMPrintModuleToFile(M, ir, &msg), msg, "can't write IR");
    else check_llvm(LLVMTargetMachineEmitToFile(tm, M, (char *)obj, LLVMObjectFile, &msg), msg, "can't write the program");
    return info;
}
