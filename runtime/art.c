// Colors and pixel art. Included by all.c after data.c.
#include "color.h"

// ---------- colors ----------
// Compiled code passes a color as the two halves of a Num.
static Color4 color_of(Num bits) { Color4 c; memcpy(&c, &bits, sizeof c); return c; }
static Num bits_of(Color4 c) { Num n; memcpy(&n, &c, sizeof n); return n; }
static uint32_t channel(float v) { return !(v > 0) ? 0 : v >= 255 ? 255 : (uint32_t)(v + 0.5f); }
static uint32_t rgba_of(Color4 c) {   // what is seen: 0xRRGGBBAA, and 0 if transparent
    uint32_t a = channel(c.a);
    return a ? channel(c.r) << 24 | channel(c.g) << 16 | channel(c.b) << 8 | a : 0;
}
static Color4 color_from(uint32_t p) { return (Color4){(float)(p >> 24), (float)(p >> 16 & 255), (float)(p >> 8 & 255), (float)(p & 255)}; }
uint32_t dn_color_rgba(Num c) { return rgba_of(color_of(c)); }
Num dn_color(const char *s) {
    Color4 c;
    if (!color_named(s, &c)) dn_fail("I don't know the color \"%s\"; use a name like \"red\" or a code like \"#ff8800\"", s);
    return bits_of(c);
}
Num dn_color_rgb(double r, double g, double b) { return bits_of((Color4){(float)r, (float)g, (float)b, 255}); }
Num dn_color_hue(double turn) {   // 0 red, 120 green, 240 blue
    double v[3];
    for (int i = 0; i < 3; i++) { double d = fabs(dn_fmod(turn - 120 * i + 180, 360) - 180); v[i] = 255 * fmin(1, fmax(0, 2 - d / 60)); }
    return dn_color_rgb(v[0], v[1], v[2]);
}
Num dn_color_scale(Num a, double k) { Color4 c = color_of(a); return bits_of((Color4){(float)(c.r * k), (float)(c.g * k), (float)(c.b * k), c.a}); }
Num dn_color_add(Num a, Num b, double sign) {
    Color4 x = color_of(a), y = color_of(b); float s = (float)sign;
    return bits_of((Color4){x.r + s * y.r, x.g + s * y.g, x.b + s * y.b, x.a});
}
Num dn_color_fade(Num a, double k) { Color4 c = color_of(a); c.a = (float)(c.a * k); return bits_of(c); }
Num dn_color_mix(Num a, Num b, double t) {   // weighted by how solid each one is
    Color4 x = color_of(a), y = color_of(b);
    double u = x.a * (1 - t), v = y.a * t, w = u + v;
    if (!(w > 0)) return (Num){0, 0};
    return bits_of((Color4){(float)((x.r * u + y.r * v) / w), (float)((x.g * u + y.g * v) / w), (float)((x.b * u + y.b * v) / w), (float)w});
}
double dn_color_part(Num a, int i) { Color4 c = color_of(a); return i == 0 ? c.r : i == 1 ? c.g : i == 2 ? c.b : c.a; }
bool dn_color_eq(Num a, Num b) { return dn_color_rgba(a) == dn_color_rgba(b); }
static bool near_(float a, float b) { return fabsf(a - b) <= 1e-3f * fmaxf(1, fmaxf(fabsf(a), fabsf(b))); }
bool dn_color_close(Num a, Num b) {
    Color4 x = color_of(a), y = color_of(b);
    return near_(x.r, y.r) && near_(x.g, y.g) && near_(x.b, y.b) && near_(x.a, y.a);
}
// Solves left == right for a color, if every channel is linear in it. s: both sides for black, then for white.
Num dn_color_solve(const Num *s) {
    float v[4][4], x[4] = {0, 0, 0, 255};
    memcpy(v, s, sizeof v);
    for (int i = 0; i < 3; i++) { float at0 = v[0][i] - v[1][i], at1 = v[2][i] - v[3][i]; x[i] = 255 * at0 / (at0 - at1); }
    Num r; memcpy(&r, x, sizeof r);
    return r;
}
static char *rgba_text(uint32_t p) {
    if (!(p & 255)) return "none";
    char b[16];
    int n = (p & 255) == 255 ? snprintf(b, sizeof b, "#%06x", p >> 8) : snprintf(b, sizeof b, "#%08x", p);
    return text_n(b, (size_t)n);
}
static char *color_text(Num c) { return rgba_text(dn_color_rgba(c)); }
