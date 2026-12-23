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

// ---------- art: a grid of pixels ----------
// A pixel is what is seen and, if it was painted with a variable, that variable's name (its ink).
typedef struct { uint32_t rgba, ink; } Pixel;
typedef struct Art { int64_t w, h; Pixel px[]; } Art;   // codegen.c reads w and h
static const char **inks;        // names by number; 0 is no name
static uint32_t ninks;
static uint32_t ink_of(const char *name) {
    for (uint32_t i = 1; i <= ninks; i++) if (!strcmp(inks[i], name)) return i;
    if (!(inks = realloc(inks, sizeof *inks * (ninks + 2)))) dn_fail("out of memory");
    inks[++ninks] = name;
    return ninks;
}
static Art *art_new(int64_t w, int64_t h) {
    if (w < 0 || h < 0 || (w && h > (1 << 24) / w)) dn_fail("an art can't be %ld by %ld pixels", w, h);
    Art *a = dn_alloc(sizeof(Art) + sizeof(Pixel) * (size_t)(w * h), false);
    a->w = w; a->h = h;
    return a;
}
static size_t art_size(const Art *a) { return sizeof(Pixel) * (size_t)(a->w * a->h); }
static Art *art_copy(const Art *a) { Art *r = art_new(a->w, a->h); memcpy(r->px, a->px, art_size(a)); return r; }
static bool art_eq(const Art *a, const Art *b) {
    if (a->w != b->w || a->h != b->h) return false;
    for (int64_t i = 0; i < a->w * a->h; i++) if (a->px[i].rgba != b->px[i].rgba) return false;
    return true;
}
static bool inside(const Art *a, int64_t x, int64_t y) { return x >= 0 && y >= 0 && x < a->w && y < a->h; }
static Pixel pixel_at(const Art *a, int64_t x, int64_t y) { return inside(a, x, y) ? a->px[y * a->w + x] : (Pixel){0, 0}; }

Art *dn_art(int64_t w, int64_t h, Num color) {
    Art *a = art_new(w, h);
    Pixel p = {dn_color_rgba(color), 0};
    for (int64_t i = 0; p.rgba && i < w * h; i++) a->px[i] = p;
    return a;
}
// A drawing from the program: dots holds the number of a color, or 0. size: width and height of the drawing. w < 0: no size was given.
Art *dn_art_make(int64_t w, int64_t h, const uint16_t *dots, int64_t size, const Num *colors, const char *const *names) {
    int64_t dw = size & 0xffffffff, dh = size >> 32;
    if (w < 0) { w = dw; h = dh; }
    if (dw > w || dh > h) dn_fail("this drawing is %ld by %ld, but the art is only %ld by %ld", dw, dh, w, h);
    Art *a = art_new(w, h);
    for (int64_t y = 0; y < dh; y++) for (int64_t x = 0; x < dw; x++) {
        int k = dots[y * dw + x];
        if (k) a->px[y * w + x] = (Pixel){dn_color_rgba(colors[k - 1]), ink_of(names[k - 1])};
    }
    return a;
}
Num dn_art_at(const Art *a, int64_t x, int64_t y) { return bits_of(color_from(pixel_at(a, x, y).rgba)); }
void dn_art_put(Art *a, int64_t x, int64_t y, Num color, uint32_t ink) { if (inside(a, x, y)) a->px[y * a->w + x] = (Pixel){dn_color_rgba(color), ink}; }

Art *dn_art_flip(const Art *a, bool upside_down) {
    Art *r = art_new(a->w, a->h);
    for (int64_t y = 0; y < a->h; y++) for (int64_t x = 0; x < a->w; x++) r->px[y * a->w + x] = upside_down ? pixel_at(a, x, a->h - 1 - y) : pixel_at(a, a->w - 1 - x, y);
    return r;
}
Art *dn_art_turn(const Art *a) {   // a quarter, clockwise
    Art *r = art_new(a->h, a->w);
    for (int64_t y = 0; y < r->h; y++) for (int64_t x = 0; x < r->w; x++) r->px[y * r->w + x] = pixel_at(a, y, a->h - 1 - x);
    return r;
}
Art *dn_art_crop(const Art *a, int64_t x0, int64_t y0, int64_t w, int64_t h) {
    Art *r = art_new(w, h);
    for (int64_t y = 0; y < h; y++) for (int64_t x = 0; x < w; x++) r->px[y * w + x] = pixel_at(a, x0 + x, y0 + y);
    return r;
}
static Pixel over(Pixel top, Pixel under) {
    uint32_t a = top.rgba & 255;
    if (a == 255 || !(under.rgba & 255)) return a ? top : under;
    if (!a) return under;
    Color4 t = color_from(top.rgba), u = color_from(under.rgba);
    float ua = u.a * (255 - t.a) / 255, all = t.a + ua;
    return (Pixel){rgba_of((Color4){(t.r * t.a + u.r * ua) / all, (t.g * t.a + u.g * ua) / all, (t.b * t.a + u.b * ua) / all, all}), 0};
}
Art *dn_art_paste(const Art *a, const Art *top, int64_t x0, int64_t y0) {
    Art *r = art_copy(a);
    for (int64_t y = 0; y < top->h; y++) for (int64_t x = 0; x < top->w; x++)
        if (inside(r, x0 + x, y0 + y)) { Pixel *p = &r->px[(y0 + y) * r->w + x0 + x]; *p = over(top->px[y * top->w + x], *p); }
    return r;
}
Art *dn_art_pour(const Art *a, int64_t x, int64_t y, Num color, uint32_t ink) {   // everything of the same color that touches (x, y)
    Art *r = art_copy(a);
    Pixel with = {dn_color_rgba(color), ink};
    if (!inside(r, x, y)) return r;
    uint32_t old = pixel_at(r, x, y).rgba;
    if (old == with.rgba) return r;
    int64_t *todo_ = dn_alloc(sizeof(int64_t) * (size_t)(r->w * r->h), false), n = 0;
    todo_[n++] = y * r->w + x;
    r->px[todo_[0]] = with;
    while (n) {
        int64_t i = todo_[--n], px = i % r->w, py = i / r->w;
        static const int dx[] = {1, -1, 0, 0}, dy[] = {0, 0, 1, -1};
        for (int k = 0; k < 4; k++) if (inside(r, px + dx[k], py + dy[k])) {
            int64_t j = (py + dy[k]) * r->w + px + dx[k];
            if (r->px[j].rgba == old) { r->px[j] = with; todo_[n++] = j; }
        }
    }
    return r;
}

// ---------- art as text ----------
typedef struct { Pixel px; const char *name; } Label;
typedef struct { Label *l; int n, cap, last; } Labels;
static Label *label_of(Labels *s, Pixel p) {   // the entry for this kind of pixel, made if needed
    if (s->n && s->l[s->last].px.rgba == p.rgba && s->l[s->last].px.ink == p.ink) return &s->l[s->last];
    int i = 0;
    while (i < s->n && (s->l[i].px.rgba != p.rgba || s->l[i].px.ink != p.ink)) i++;
    if (i == s->n) {
        if (s->n == s->cap) {
            Label *l = dn_alloc(sizeof(Label) * (size_t)(s->cap = s->cap ? s->cap * 2 : 16), true);
            if (s->n) memcpy(l, s->l, sizeof(Label) * (size_t)s->n);
            s->l = l;
        }
        s->l[s->n++] = (Label){p, NULL};
    }
    s->last = i;
    return &s->l[i];
}
static bool blank(Pixel p) { return !p.rgba && !p.ink; }
static Labels labels_of(const Art *a) {
    Labels s = {0};
    for (int64_t i = 0; i < a->w * a->h; i++) if (!blank(a->px[i])) label_of(&s, a->px[i]);
    return s;
}
static char *art_rows(const Art *a, Labels *s, const char *indent) {
    size_t w = 1, k = strlen(indent);
    for (int i = 0; i < s->n; i++) if (strlen(s->l[i].name) > w) w = strlen(s->l[i].name);
    char *t = dn_alloc((size_t)a->h * ((size_t)a->w * (w + 1) + k + 1) + 1, false), *q = t;
    for (int64_t y = 0; y < a->h; y++) {
        if (y) *q++ = '\n';
        q = stpcpy(q, indent);
        for (int64_t x = 0; x < a->w; x++) {
            Pixel p = a->px[y * a->w + x];
            const char *n = blank(p) ? "." : label_of(s, p)->name;
            q = stpcpy(q, n);
            if (x < a->w - 1) for (size_t i = strlen(n); i < w + 1; i++) *q++ = ' ';
        }
    }
    *q = 0;
    return t;
}
static char *art_text(const Art *a) {
    Labels s = labels_of(a);
    for (int i = 0; i < s.n; i++) s.l[i].name = s.l[i].px.ink ? inks[s.l[i].px.ink] : rgba_text(s.l[i].px.rgba);
    return art_rows(a, &s, "");
}
static bool label_taken(const Labels *s, const char *name, const char *art) {
    for (int i = 0; i < s->n; i++) if (s->l[i].name && !strcmp(s->l[i].name, name)) return true;
    return !strcmp(name, art) || !strcmp(name, "e") || !strcmp(name, "i");   // these mean something already
}
char *dn_art_code(const Art *a, const char *name) {   // the art as DeniC source
    for (const char *c = name; ; c++) {
        if (c > name && !*c) break;
        if (!isalpha((unsigned char)*c) && *c != '_' && !(*c & 0x80) && (c == name || !isdigit((unsigned char)*c))) dn_fail("\"%s\" can't be the name of an art; use letters and digits", name);
    }
    Labels s = labels_of(a);
    for (int i = 0; i < s.n; i++) if (s.l[i].px.ink && !label_taken(&s, inks[s.l[i].px.ink], name)) s.l[i].name = inks[s.l[i].px.ink];
    int next = 0;
    for (int i = 0; i < s.n; i++) while (!s.l[i].name) {
        char *n = next < 26 ? text_n((char[]){(char)('a' + next)}, 1) : dn_concat("c", dn_num_text((Num){next - 25, 1}));
        next++;
        if (!label_taken(&s, n, name)) s.l[i].name = n;
    }
    char *r = "";
    for (int i = 0; i < s.n; i++) r = dn_concat(r, dn_concat(dn_concat("var ", s.l[i].name), dn_concat(dn_concat(": color = \"", rgba_text(s.l[i].px.rgba)), "\"\n")));
    r = dn_concat(dn_concat(dn_concat(r, "art "), name), dn_concat(dn_concat(" ", dn_num_text((Num){a->w, 1})), dn_concat(" by ", dn_num_text((Num){a->h, 1}))));
    return dn_concat(dn_concat(r, " {\n"), dn_concat(art_rows(a, &s, "    "), "\n}\n"));
}
List *dn_art_colors(const Art *a) {   // every visible color once, in reading order
    List *l = dn_list(0, "k");
    Labels s = {0};
    for (int64_t i = 0; i < a->w * a->h; i++) if (a->px[i].rgba) label_of(&s, (Pixel){a->px[i].rgba, 0});
    for (int i = 0; i < s.n; i++) *(Num *)dn_list_push(l, "k") = bits_of(color_from(s.l[i].px.rgba));
    return l;
}
void dn_show(const Art *a) {   // half blocks: two rows of pixels in one line of text
    if (!isatty(1) && !getenv("FORCE_COLOR")) { dn_print(art_text(a), true); return; }
    for (int64_t y = 0; y < a->h; y += 2) {
        for (int64_t x = 0; x < a->w; x++) {
            uint32_t t = pixel_at(a, x, y).rgba, b = pixel_at(a, x, y + 1).rgba, f = t ? t : b;
            if (!f) { fputs("\033[0m ", stdout); continue; }
            printf("\033[0;38;2;%u;%u;%um", f >> 24, f >> 16 & 255, f >> 8 & 255);
            if (t && b) printf("\033[48;2;%u;%u;%um", b >> 24, b >> 16 & 255, b >> 8 & 255);
            fputs(t ? "\u2580" : "\u2584", stdout);
        }
        fputs("\033[0m\n", stdout);
    }
}
