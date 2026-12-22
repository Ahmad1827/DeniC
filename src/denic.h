// DeniC compiler: shared declarations.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

// ---------- source and errors ----------
typedef struct { int line, col; } Pos;
extern const char *src_name, *src_text;
_Noreturn void error_at(Pos p, const char *fmt, ...);
void *xalloc(size_t n);
char *fmt_str(const char *fmt, ...);

// ---------- tokens ----------
typedef enum {
    T_EOF, T_NL, T_NUM, T_TEXT, T_ID, T_KW, T_OP
} TokKind;
typedef struct {
    TokKind kind;
    Pos pos;
    char *s;         // text of the token; for T_TEXT the raw contents
    bool tight;      // no space before this token
    int primes;      // f'' has 2
} Token;
Token *lex(const char *text, Pos start, int *count);

// ---------- syntax tree ----------
typedef enum {
    E_NUM, E_TEXT, E_BOOL, E_ID, E_BIN, E_NEG, E_NOT, E_FACT, E_CALL, E_INDEX, E_FIELD,
    E_LIST, E_IF, E_INTERP, E_RANGE, E_CHAIN
} ExprKind;
typedef enum { OP_ADD = '+', OP_SUB = '-', OP_MUL = '*', OP_DIV = '/', OP_MOD = '%', OP_POW = '^',
    OP_LT = 256, OP_LE, OP_GT, OP_GE, OP_EQ, OP_NE, OP_AND, OP_OR } Op;
typedef struct Expr Expr;
struct Expr {
    ExprKind kind;
    Pos pos;
    int op, primes, n;     // n: number of args; E_RANGE: op=1 means exclusive (..<)
    char *s;
    Expr *a, *b, *c;
    Expr **args;
    int *ops;              // E_CHAIN: a < b < c
};
typedef struct TypeRef { Pos pos; char *name; struct TypeRef *elem; } TypeRef;
typedef enum { S_VAR, S_LET, S_BOND, S_SET, S_IF, S_WHILE, S_FOR, S_REPEAT, S_RETURN, S_BREAK, S_CONTINUE, S_REWIND, S_EXPR, S_BLOCK } StmtKind;
typedef struct Stmt Stmt;
struct Stmt {
    StmtKind kind;
    Pos pos;
    char **names; Pos *npos; int n;   // var names, or `keeping` names
    TypeRef *type;
    bool remember; long limit;
    int op;                           // compound assignment operator, or 0
    Expr *a, *b;
    Stmt *body, *other;
    Stmt **list; int nlist;           // S_BLOCK
    char *text;                       // S_BOND: source text
};
typedef enum { F_FN, F_MATH, F_DIVIDE, F_EXTERN } FuncKind;
typedef struct Func Func;
struct Func {
    FuncKind kind;
    Pos pos;
    char *name;
    char **params; TypeRef **ptypes; int n;
    TypeRef *ret;
    Stmt *body;                       // F_FN
    Expr *expr;                       // F_MATH
    Stmt *none, *one, *two;           // F_DIVIDE (blocks)
    char *onev, *lv, *rv;
    char *lib;                        // F_EXTERN
    Func *deriv;                      // cached derivative
    int pure;                         // 0 unknown, 1 checking, 2 pure, 3 impure
    void *cg;                         // codegen data
    Func *next;
};
typedef struct { Func *funcs; Stmt *top; } Program;
Program parse(const char *text);
Expr *parse_embedded(const char *text, Pos pos);

// ---------- symbolic math (symbolic.c) ----------
Func *find_func(const char *name);
Expr *mk(ExprKind k, Pos p);
Expr *mk_bin(int op, Expr *a, Expr *b);
Expr *mk_num(long n, Pos p);
Expr *mk_id(const char *name, Pos p);
Expr *mk_call(const char *f, Pos p, int n, ...);
Expr *simplify(Expr *e);
Expr *differentiate(Expr *e, const char *var);
Func *derivative_of(Func *f, int order, Pos p);
int count_var(Expr *e, const char *var);
Expr *invert(Expr *lhs, Expr *rhs, const char *var);   // NULL if not possible symbolically

// ---------- code generation ----------
typedef struct { bool game; char *libs[32]; int nlibs; } LinkInfo;
LinkInfo codegen(Program *p, const char *runtime_bc, const char *obj, const char *ir);
