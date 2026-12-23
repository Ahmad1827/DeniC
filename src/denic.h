// DeniC compiler: shared declarations.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

// ---------- source and errors ----------
typedef struct { int line, col, file; } Pos;
typedef struct { const char *name, *text, *real; } Source;
extern Source sources[];
int load_source(const char *path, int from, Pos p);   // -1 if it is already loaded
_Noreturn void error_at(Pos p, const char *fmt, ...);
void *xalloc(size_t n);
char *fmt_str(const char *fmt, ...);

// ---------- tokens ----------
typedef enum {
    T_EOF, T_NL, T_NUM, T_TEXT, T_ID, T_KW, T_OP, T_DRAWING
} TokKind;
typedef struct {
    TokKind kind;
    Pos pos;
    char *s;         // text of the token; for T_TEXT and T_DRAWING the raw contents
    bool tight;      // no space before this token
    int primes;      // f'' has 2
} Token;
Token *lex(const char *text, Pos start, int *count);

// ---------- syntax tree ----------
typedef enum {
    E_NUM, E_TEXT, E_BOOL, E_ID, E_BIN, E_NEG, E_NOT, E_FACT, E_CALL, E_INDEX, E_FIELD,
    E_LIST, E_IF, E_INTERP, E_RANGE, E_CHAIN, E_MAP, E_LAMBDA, E_MATCH
} ExprKind;
typedef enum { OP_ADD = '+', OP_SUB = '-', OP_MUL = '*', OP_DIV = '/', OP_MOD = '%', OP_POW = '^',
    OP_LT = 256, OP_LE, OP_GT, OP_GE, OP_EQ, OP_NE, OP_AND, OP_OR } Op;
typedef struct Expr Expr;
// One case of a match: a literal, a variant with names for its fields, or else.
typedef struct { Pos pos; Expr *lit; char *variant; char **binds; int nbinds; bool named; } Arm;
struct Expr {
    ExprKind kind;
    Pos pos;
    int op, primes, n;     // n: number of args; E_RANGE: op=1 means exclusive (..<)
    char *s;
    Expr *a, *b, *c;
    Expr **args;
    int *ops;              // E_CHAIN: a < b < c
    char **names;          // E_CALL: names of named arguments (or NULL); E_LAMBDA: parameters
    int nnames;
    Arm *arms;             // E_MATCH: args[i] is the value of arms[i]
};
typedef struct TypeRef { Pos pos; char *name; struct TypeRef *elem, *key; } TypeRef;
typedef enum { S_VAR, S_LET, S_BOND, S_SET, S_IF, S_WHILE, S_FOR, S_REPEAT, S_RETURN, S_BREAK, S_CONTINUE, S_REWIND, S_EXPR, S_BLOCK, S_MATCH,
    S_FLOW, S_WHY, S_IMAGINE, S_KEEP, S_ART } StmtKind;
typedef struct Stmt Stmt;
// The rows of an art block. dots: 1 + the place of the pixel's color in names, or 0 for an empty pixel.
typedef struct { int w, h, n; unsigned short *dots; char **names; Pos *npos; } Drawing;
typedef enum { BOND_EQUAL, BOND_LIMIT, BOND_WISH, BOND_RATE } BondKind;   // runtime/bond.c uses the same numbers
struct Stmt {
    StmtKind kind;
    Pos pos;
    char **names; Pos *npos; int n;   // var names, or `keeping` names
    TypeRef *type;
    bool remember; long limit;
    int op;                           // compound assignment operator, or 0; S_BOND: BondKind
    Expr *a, *b;                      // S_ART: width and height, or NULL
    Drawing *art;
    Stmt *body, *other;
    Stmt **list; int nlist;           // S_BLOCK; S_MATCH: list[i] is the body of arms[i]
    Arm *arms;
    char *text;                       // S_ART: the rows; S_BOND: source text; `other` is the next part of 0 <= x <= 9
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
typedef struct { Pos pos; char *name; char **fields; TypeRef **types; int n; } VariantDef;
typedef struct TypeDef { Pos pos; char *name; bool is_enum; VariantDef *v; int n; Stmt *bonds; void *cg; struct TypeDef *next; } TypeDef;
typedef struct { Func *funcs; TypeDef *types; Stmt *top; } Program;
Program parse(int file);
Expr *parse_embedded(const char *text, Pos pos);
Drawing *read_drawing(const char *text, Pos pos, bool (*is_color)(const char *name));

// ---------- symbolic math (symbolic.c) ----------
Func *find_func(const char *name);
Expr *mk(ExprKind k, Pos p);
Expr *mk_bin(int op, Expr *a, Expr *b);
Expr *mk_num(long n, Pos p);
Expr *mk_id(const char *name, Pos p);
Expr *mk_call(const char *f, Pos p, int n, ...);
Expr *simplify(Expr *e);
Expr *differentiate(Expr *e, const char *var);
char *formula(Expr *e);               // readable text of an expression
Func *derivative_of(Func *f, int order, Pos p);
int count_var(Expr *e, const char *var);
Expr *invert(Expr *lhs, Expr *rhs, const char *var);   // NULL if not possible symbolically

// ---------- code generation ----------
typedef struct { bool game; char *libs[32]; int nlibs; } LinkInfo;
LinkInfo codegen(Program *p, const char *runtime_bc, const char *obj, const char *ir);
