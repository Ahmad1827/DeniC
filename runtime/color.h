// Colors by name or code. Shared by the compiler, the runtime and the game window.
#pragma once
#include <stdbool.h>
#include <string.h>

typedef struct { float r, g, b, a; } Color4;   // 0 to 255; may go beyond while calculating

static bool color_named(const char *s, Color4 *out) {
    static const struct { const char *n; Color4 c; } t[] = {
        {"white", {255, 255, 255, 255}}, {"black", {0, 0, 0, 255}}, {"red", {230, 57, 70, 255}}, {"pink", {255, 143, 177, 255}}, {"blue", {69, 123, 220, 255}},
        {"green", {67, 170, 110, 255}}, {"yellow", {255, 209, 102, 255}}, {"orange", {244, 140, 66, 255}}, {"purple", {140, 90, 200, 255}}, {"gray", {130, 130, 140, 255}},
        {"none", {0, 0, 0, 0}}};
    for (size_t i = 0; i < sizeof t / sizeof *t; i++) if (!strcmp(t[i].n, s)) { *out = t[i].c; return true; }
    size_t n = strlen(s);
    if (*s != '#' || (n != 4 && n != 7 && n != 9)) return false;   // #f80, #ff8800 or #ff880080
    int d[8] = {0, 0, 0, 0, 0, 0, 15, 15};
    for (size_t i = 1; i < n; i++) {
        const char *hex = "0123456789abcdef", *p = strchr(hex, s[i] >= 'A' && s[i] <= 'F' ? s[i] + 32 : s[i]);
        if (!p) return false;
        if (n == 4) d[2 * i - 2] = d[2 * i - 1] = (int)(p - hex); else d[i - 1] = (int)(p - hex);
    }
    *out = (Color4){(float)(d[0] * 16 + d[1]), (float)(d[2] * 16 + d[3]), (float)(d[4] * 16 + d[5]), (float)(d[6] * 16 + d[7])};
    return true;
}
