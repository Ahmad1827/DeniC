#include "denic.h"
#include <ctype.h>
#include <string.h>

static const char *keywords[] = {"var", "let", "bond", "keeping", "remember", "rewind", "by", "if", "then", "else", "while",
    "for", "in", "repeat", "until", "return", "break", "continue", "fn", "divide", "extern", "true", "false", "and", "or", "not",
    "struct", "enum", "match", "use", NULL};
static const char *operators[] = {"..<", "..", "->", "=>", "==", "!=", "<=", ">=", "+=", "-=", "*=", "/=",
    "+", "-", "*", "/", "%", "^", "<", ">", "=", "(", ")", "[", "]", "{", "}", ",", ":", ".", "!", NULL};

static char *slice(const char *a, const char *b) {
    char *s = xalloc((size_t)(b - a) + 1);
    memcpy(s, a, (size_t)(b - a));
    return s;
}
// After `art heart` or `art heart 8 by 7`, a { starts a drawing: rows of pixels instead of statements.
static bool drawing_ahead(Token *t, int n) {
    int i = n;
    while (i && t[i - 1].kind != T_NL && !(t[i - 1].kind == T_OP && strchr("{}", t[i - 1].s[0]))) i--;
    if (i < n && t[i].kind == T_KW && !strcmp(t[i].s, "remember")) { i++; if (i < n && t[i].kind == T_NUM) i++; }
    if (i + 1 >= n || t[i].kind != T_ID || strcmp(t[i].s, "art") || t[i + 1].kind != T_ID) return false;
    if (i + 2 == n) return true;
    for (i += 3; i < n; i++) if (t[i].kind == T_KW && !strcmp(t[i].s, "by")) return true;
    return false;
}
static bool idstart(char c) { return isalpha((unsigned char)c) || c == '_' || (c & 0x80); }

Token *lex(const char *text, Pos start, int *count) {
    int cap = 64, n = 0, depth = 0;
    char nest[256];
    Token *t = xalloc(sizeof(Token) * (size_t)cap);
    const char *p = text, *line = text - (start.col - 1);
    int ln = start.line;
#define POS ((Pos){ln, (int)(p - line) + 1, start.file})
#define ADD(k, str, ps) do { \
        if (n + 2 >= cap) { Token *u = xalloc(sizeof(Token) * (size_t)cap * 2); memcpy(u, t, sizeof(Token) * (size_t)n); t = u; cap *= 2; } \
        t[n++] = (Token){k, ps, str, tight, 0}; } while (0)
    for (;;) {
        bool tight = true;
        while (*p == ' ' || *p == '\t' || *p == '\r') { p++; tight = false; }
        if (p[0] == '/' && p[1] == '/') { while (*p && *p != '\n') p++; continue; }
        Pos pos = POS;
        if (!*p) { ADD(T_NL, "end of line", pos); ADD(T_EOF, "end of file", pos); break; }
        if (*p == '\n' || *p == ';') {
            bool inside = depth && nest[depth - 1] != '{';
            if (!inside && n && t[n - 1].kind != T_NL) ADD(T_NL, "end of line", pos);
            if (*p++ == '\n') { ln++; line = p; }
            continue;
        }
        if (isdigit((unsigned char)*p)) {
            const char *s = p;
            while (isdigit((unsigned char)*p)) p++;
            if (*p == '.' && isdigit((unsigned char)p[1])) { p++; while (isdigit((unsigned char)*p)) p++; }
            if ((*p == 'e' || *p == 'E') && (isdigit((unsigned char)p[1]) || ((p[1] == '-' || p[1] == '+') && isdigit((unsigned char)p[2])))) {
                p += 2; while (isdigit((unsigned char)*p)) p++;
            }
            ADD(T_NUM, slice(s, p), pos);
            continue;
        }
        if (idstart(*p)) {
            const char *s = p;
            while (idstart(*p) || isdigit((unsigned char)*p)) p++;
            char *w = slice(s, p);
            TokKind k = T_ID;
            for (int i = 0; keywords[i]; i++) if (!strcmp(w, keywords[i])) k = T_KW;
            ADD(k, w, pos);
            while (*p == '\'') { t[n - 1].primes++; p++; }
            continue;
        }
        if (*p == '"') {
            const char *s = ++p;
            int braces = 0;
            while (*p && *p != '\n' && (*p != '"' || braces)) {
                if (*p == '\\' && p[1]) p++;
                else if (*p == '{') braces++;
                else if (*p == '}' && braces) braces--;
                p++;
            }
            if (*p != '"') error_at(pos, "this text never ends: add a closing \"");
            ADD(T_TEXT, slice(s, p), pos);
            p++;
            continue;
        }
        const char *op = NULL;
        for (int i = 0; operators[i]; i++) if (!strncmp(p, operators[i], strlen(operators[i]))) { op = operators[i]; break; }
        if (!op) error_at(pos, "I don't know the character '%c'", *p);
        if (*op == '{' && drawing_ahead(t, n)) {
            const char *s = ++p;
            while (*p && *p != '}') {
                if (p[0] == '/' && p[1] == '/') { while (*p && *p != '\n') p++; continue; }
                if (*p++ == '\n') { ln++; line = p; }
            }
            if (!*p) error_at(pos, "this { is never closed");
            ADD(T_DRAWING, slice(s, p++), pos);
            continue;
        }
        if (strchr("([{", *op)) {
            if (depth == 256) error_at(pos, "brackets are nested too deeply");
            nest[depth++] = *op;
        } else if (strchr(")]}", *op) && depth) depth--;
        ADD(T_OP, (char *)op, pos);
        p += strlen(op);
    }
    *count = n;
    return t;
}
