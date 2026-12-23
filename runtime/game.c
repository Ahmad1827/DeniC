// Game support: a thin layer over raylib. Functions are listed in src/codegen.c.
#include <raylib.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "color.h"

typedef struct { double x, y; } Vec2;
static int started, drawing;
static void end_frame(void) { if (drawing) { EndDrawing(); drawing = 0; } }
static void need_window(void) { if (!started) { fflush(stdout); fputs("DeniC stopped: call window.start(width, height, \"title\") first\n", stderr); exit(1); } }
void dng_window_start(int64_t w, int64_t h, const char *title) {
    SetTraceLogLevel(LOG_WARNING);
    SetConfigFlags(FLAG_MSAA_4X_HINT | FLAG_VSYNC_HINT);
    InitWindow((int)w, (int)h, title);
    if (!IsWindowReady()) { fputs("DeniC stopped: can't open a window (is there a display?)\n", stderr); exit(1); }
    SetTargetFPS(60);
    started = 1;
}
int dng_window_open(void) {   // finishes the last frame and begins a new one
    need_window();
    end_frame();
    if (WindowShouldClose()) { CloseWindow(); started = 0; return 0; }
    BeginDrawing(); drawing = 1;
    return 1;
}
void dng_window_close(void) { need_window(); end_frame(); CloseWindow(); exit(0); }
double dng_window_dt(void) { double t = GetFrameTime(); return t > 0.05 ? 0.05 : t; }
double dng_window_time(void) { return GetTime(); }
void dng_window_screenshot(const char *path) {   // shows what was drawn up to the last frame
    need_window();
    end_frame();
    Image i = LoadImageFromScreen(); ExportImage(i, path); UnloadImage(i);
    BeginDrawing(); drawing = 1;
}
static Color rgba(unsigned c) { return (Color){(unsigned char)(c >> 24), (unsigned char)(c >> 16), (unsigned char)(c >> 8), (unsigned char)c}; }
static Color color(const char *name) {   // for plots
    Color4 c = {0};
    color_named(name, &c);
    return (Color){(unsigned char)c.r, (unsigned char)c.g, (unsigned char)c.b, (unsigned char)c.a};
}
static Vector2 v2(double x, double y) { return (Vector2){(float)x, (float)y}; }
void dng_draw_clear(unsigned c) { need_window(); ClearBackground(rgba(c)); }
void dng_draw_circle(double x, double y, double r, unsigned c) { need_window(); DrawCircleV(v2(x, y), (float)r, rgba(c)); }
void dng_draw_ring(double x, double y, double in, double out, unsigned c) { need_window(); DrawRing(v2(x, y), (float)in, (float)out, 0, 360, 48, rgba(c)); }
void dng_draw_rect(double x, double y, double w, double h, unsigned c) { need_window(); DrawRectangleV(v2(x, y), v2(w, h), rgba(c)); }
void dng_draw_line(double x, double y, double a, double b, double w, unsigned c) { need_window(); DrawLineEx(v2(x, y), v2(a, b), (float)w, rgba(c)); }
void dng_draw_heart(double x, double y, double size, unsigned c) {   // two circles and a turned square
    need_window();
    Color k = rgba(c);
    float a = (float)(size * 0.5), d = a * 0.70711f;
    DrawRectanglePro((Rectangle){(float)x, (float)y, a * 2, a * 2}, v2(a, a), 45, k);
    DrawCircleV(v2(x - d, y - d), a, k);
    DrawCircleV(v2(x + d, y - d), a, k);
}
void dng_draw_text(const char *s, double x, double y, double size, unsigned c) { need_window(); DrawText(s, (int)x, (int)y, (int)size, rgba(c)); }
double dng_draw_text_width(const char *s, double size) { need_window(); return MeasureText(s, (int)size); }
static int key(const char *s) {
    static const struct { const char *n; int k; } t[] = {{"left", KEY_LEFT}, {"right", KEY_RIGHT}, {"up", KEY_UP}, {"down", KEY_DOWN}, {"space", KEY_SPACE},
        {"enter", KEY_ENTER}, {"shift", KEY_LEFT_SHIFT}, {"ctrl", KEY_LEFT_CONTROL}, {"tab", KEY_TAB}, {"backspace", KEY_BACKSPACE}, {"escape", KEY_ESCAPE}};
    for (size_t i = 0; i < sizeof t / sizeof *t; i++) if (!strcmp(t[i].n, s)) return t[i].k;
    if (s[0] && !s[1]) { if (s[0] >= 'a' && s[0] <= 'z') return s[0] - 32; if ((s[0] >= 'A' && s[0] <= 'Z') || (s[0] >= '0' && s[0] <= '9')) return s[0]; }
    fflush(stdout); fprintf(stderr, "DeniC stopped: I don't know the key \"%s\"\n", s); exit(1);
}
int dng_key_down(const char *k) { return IsKeyDown(key(k)); }
int dng_key_pressed(const char *k) { return IsKeyPressed(key(k)); }
Vec2 dng_mouse_pos(void) { Vector2 p = GetMousePosition(); return (Vec2){p.x, p.y}; }
int dng_mouse_down(void) { return IsMouseButtonDown(MOUSE_BUTTON_LEFT); }
int dng_mouse_pressed(void) { return IsMouseButtonPressed(MOUSE_BUTTON_LEFT); }
int dng_key_released(const char *k) { return IsKeyReleased(key(k)); }
void dng_draw_triangle(double ax, double ay, double bx, double by, double cx, double cy, unsigned c) {
    need_window();
    if ((bx - ax) * (cy - ay) - (by - ay) * (cx - ax) > 0) { double t = bx; bx = cx; cx = t; t = by; by = cy; cy = t; }   // raylib wants one direction
    DrawTriangle(v2(ax, ay), v2(bx, by), v2(cx, cy), rgba(c));
}
void dng_draw_image(const char *path, double x, double y, double scale) {   // each file is loaded once
    static struct { char *path; Texture2D t; } cache[256]; static int n;
    need_window();
    int i = 0;
    while (i < n && strcmp(cache[i].path, path)) i++;
    if (i == n) {
        if (n == 256) { fputs("DeniC stopped: too many different images\n", stderr); exit(1); }
        Texture2D t = LoadTexture(path);
        if (!t.id) { fflush(stdout); fprintf(stderr, "DeniC stopped: can't load the image %s\n", path); exit(1); }
        cache[n].path = strdup(path); cache[n++].t = t;
    }
    DrawTextureEx(cache[i].t, v2(x, y), 0, (float)scale, WHITE);
}
typedef struct { int64_t w, h; struct { uint32_t rgba, ink; } px[]; } Art;   // as in runtime/art.c
void dng_draw_art(const Art *a, double x, double y, double scale) {   // sharp squares, without gaps at any scale
    need_window();
    for (int64_t j = 0; j < a->h; j++) for (int64_t i = 0, k; i < a->w; i = k) {
        uint32_t c = a->px[j * a->w + i].rgba;
        for (k = i + 1; k < a->w && a->px[j * a->w + k].rgba == c; k++) ;
        if (!(c & 255)) continue;
        float l = floorf((float)(x + (double)i * scale)), r = floorf((float)(x + (double)k * scale)), t = floorf((float)(y + (double)j * scale)), b = floorf((float)(y + (double)(j + 1) * scale));
        DrawRectangleRec((Rectangle){l, t, r - l, b - t}, rgba(c));
    }
}
static int audio(void) {
    static int state;
    if (!state) {
        SetTraceLogLevel(LOG_ERROR); InitAudioDevice();
        state = IsAudioDeviceReady() ? 1 : 2;
        if (state == 2) fputs("DeniC: no sound device, continuing without sound\n", stderr);
    }
    return state == 1;
}
void dng_sound_tone(double freq, double seconds) {
    static Sound recent[16]; static int next;
    if (!(freq > 0 && freq < 22050 && seconds > 0 && seconds <= 60)) { fflush(stdout); fputs("DeniC stopped: sound.tone needs a frequency below 22050 and at most 60 seconds\n", stderr); exit(1); }
    if (!audio()) return;
    int n = (int)(seconds * 44100);
    short *d = MemAlloc((unsigned)n * 2);
    for (int i = 0; i < n; i++) {
        double t = i / 44100.0, fade = fmin(1, fmin(t, seconds - t) / 0.01);   // no clicks at the ends
        d[i] = (short)(9000 * fade * sin(2 * PI * freq * t));
    }
    Wave w = {.frameCount = (unsigned)n, .sampleRate = 44100, .sampleSize = 16, .channels = 1, .data = d};
    if (IsSoundValid(recent[next])) UnloadSound(recent[next]);
    PlaySound(recent[next] = LoadSoundFromWave(w));
    next = (next + 1) % 16;
    UnloadWave(w);
}
void dng_sound_play(const char *path) {
    static struct { char *path; Sound s; } cache[64]; static int n;
    if (!audio()) return;
    int i = 0;
    while (i < n && strcmp(cache[i].path, path)) i++;
    if (i == n) {
        Sound s = LoadSound(path);
        if (n == 64 || !IsSoundValid(s)) { fflush(stdout); fprintf(stderr, "DeniC stopped: can't load the sound %s\n", path); exit(1); }
        cache[n].path = strdup(path); cache[n++].s = s;
    }
    PlaySound(cache[i].s);
}

// ---------- plots ----------
static double nice_step(double range) {
    double p = pow(10, floor(log10(range / 8))), r = range / 8 / p;
    return p * (r < 1.5 ? 1 : r < 3.5 ? 2 : r < 7.5 ? 5 : 10);
}
static int cmp_double(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return (x > y) - (x < y); }
void dng_plot(double (**f)(double), const char **names, int n, double a, double b, const char *file) {
    enum { W = 900, H = 600, L = 70, R = 20, T = 20, D = 40, PTS = W - L - R };
    static const char *colors[] = {"red", "blue", "green", "orange", "purple", "pink", "yellow", "black"};
    if (!(isfinite(a) && isfinite(b) && a < b)) { fflush(stdout); fputs("DeniC stopped: plot needs a range that goes from a smaller to a larger number\n", stderr); exit(1); }
    if (started) { fflush(stdout); fputs("DeniC stopped: plot can't be used while a game window is open\n", stderr); exit(1); }
    double *y = malloc(sizeof(double) * PTS * (size_t)n), *s = malloc(sizeof(double) * PTS * (size_t)n);
    int m = 0;
    for (int k = 0; k < n; k++) for (int i = 0; i < PTS; i++) { double v = y[k * PTS + i] = f[k](a + (b - a) * i / (PTS - 1)); if (isfinite(v)) s[m++] = v; }
    double lo = -1, hi = 1;
    if (m) {
        qsort(s, (size_t)m, sizeof *s, cmp_double);
        lo = s[0]; hi = s[m - 1];
        double p = s[m / 50], q = s[m - 1 - m / 50];   // ignore spikes such as tan(x)
        if (hi - lo > 8 * (q - p) && q > p) { lo = p - (q - p) * 0.3; hi = q + (q - p) * 0.3; }
        if (hi - lo < 1e-12 * fmax(1, fabs(hi))) { lo -= 1; hi += 1; }
        double pad = (hi - lo) * 0.06; lo -= pad; hi += pad;
    }
    SetTraceLogLevel(LOG_WARNING);
    SetConfigFlags(FLAG_MSAA_4X_HINT | FLAG_VSYNC_HINT | (file ? FLAG_WINDOW_HIDDEN : 0));
    InitWindow(W, H, "DeniC plot");
    if (!IsWindowReady()) { fputs("DeniC stopped: can't open a window (is there a display?)\n", stderr); exit(1); }
    SetTargetFPS(60);
    double sx = PTS / (b - a), sy = (H - T - D) / (hi - lo);
#define PX(v) ((float)(L + ((v) - a) * sx))
#define PY(v) ((float)(H - D - ((v) - lo) * sy))
    for (int frame = 0; file ? frame < 2 : !WindowShouldClose(); frame++) {
        BeginDrawing();
        ClearBackground((Color){250, 250, 252, 255});
        Color grid = {225, 226, 232, 255}, ink = {70, 72, 85, 255};
        double st = nice_step(b - a);
        for (double v = ceil(a / st) * st; v <= b + st * 1e-9; v += st) { DrawLineV(v2(PX(v), T), v2(PX(v), H - D), grid); const char *t = TextFormat("%g", fabs(v) < st * 1e-9 ? 0 : v); DrawText(t, (int)PX(v) - MeasureText(t, 10) / 2, H - D + 10, 10, ink); }
        st = nice_step(hi - lo);
        for (double v = ceil(lo / st) * st; v <= hi; v += st) { DrawLineV(v2(L, PY(v)), v2(W - R, PY(v)), grid); const char *t = TextFormat("%g", fabs(v) < st * 1e-9 ? 0 : v); DrawText(t, L - 10 - MeasureText(t, 10), (int)PY(v) - 5, 10, ink); }
        if (a <= 0 && b >= 0) DrawLineEx(v2(PX(0), T), v2(PX(0), H - D), 1.5f, ink);
        if (lo <= 0 && hi >= 0) DrawLineEx(v2(L, PY(0)), v2(W - R, PY(0)), 1.5f, ink);
        BeginScissorMode(L, T, PTS, H - T - D);
        for (int k = 0; k < n; k++) for (int i = 1; i < PTS; i++) {
            double p = y[k * PTS + i - 1], q = y[k * PTS + i];
            if (isfinite(p) && isfinite(q) && !(fabs(q - p) > (hi - lo) && p * q < 0)) DrawLineEx(v2(L + i - 1, PY(p)), v2(L + i, PY(q)), 2.5f, color(colors[k]));
        }
        EndScissorMode();
        for (int k = 0; k < n; k++) { DrawRectangle(L + 14, T + 14 + 24 * k, 14, 14, color(colors[k])); DrawText(names[k], L + 36, T + 12 + 24 * k, 20, ink); }
        Vector2 mp = GetMousePosition();
        if (!file && mp.x >= L && mp.x < W - R && mp.y >= T && mp.y < H - D) {
            int i = (int)mp.x - L;
            DrawLineV(v2(mp.x, T), v2(mp.x, H - D), ink);
            for (int k = 0; k < n; k++) { double v = y[k * PTS + i]; if (isfinite(v) && v > lo && v < hi) { DrawCircleV(v2(mp.x, PY(v)), 4, color(colors[k])); DrawText(TextFormat("(%.4g, %.4g)", a + i / sx, v), (int)mp.x + 8, (int)PY(v) - 18, 10, ink); } }
        }
        EndDrawing();
    }
    if (file) {
        Image im = LoadImageFromScreen();
        if (!ExportImage(im, file)) { fflush(stdout); fprintf(stderr, "DeniC stopped: can't write %s\n", file); exit(1); }
        UnloadImage(im);
    }
    CloseWindow();
    free(y); free(s);
}
