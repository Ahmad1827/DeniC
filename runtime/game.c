// Game support: a thin layer over raylib. Functions are listed in src/codegen.c.
#include <raylib.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
static Color color(const char *s) {
    static const struct { const char *n; Color c; } t[] = {
        {"white", {255,255,255,255}}, {"black", {0,0,0,255}}, {"red", {230,57,70,255}}, {"pink", {255,143,177,255}}, {"blue", {69,123,220,255}},
        {"green", {67,170,110,255}}, {"yellow", {255,209,102,255}}, {"orange", {244,140,66,255}}, {"purple", {140,90,200,255}}, {"gray", {130,130,140,255}}};
    for (size_t i = 0; i < sizeof t / sizeof *t; i++) if (!strcmp(t[i].n, s)) return t[i].c;
    size_t n = strlen(s); char *end;
    if (*s == '#' && (n == 7 || n == 9)) {
        unsigned long v = strtoul(s + 1, &end, 16);
        if (!*end) { if (n == 7) v = v << 8 | 255; return (Color){(unsigned char)(v >> 24), (unsigned char)(v >> 16), (unsigned char)(v >> 8), (unsigned char)v}; }
    }
    fflush(stdout); fprintf(stderr, "DeniC stopped: I don't know the color \"%s\"; use a name like \"red\" or a code like \"#ff8800\"\n", s); exit(1);
}
static Vector2 v2(double x, double y) { return (Vector2){(float)x, (float)y}; }
void dng_draw_clear(const char *c) { need_window(); ClearBackground(color(c)); }
void dng_draw_circle(double x, double y, double r, const char *c) { need_window(); DrawCircleV(v2(x, y), (float)r, color(c)); }
void dng_draw_ring(double x, double y, double in, double out, const char *c) { need_window(); DrawRing(v2(x, y), (float)in, (float)out, 0, 360, 48, color(c)); }
void dng_draw_rect(double x, double y, double w, double h, const char *c) { need_window(); DrawRectangleV(v2(x, y), v2(w, h), color(c)); }
void dng_draw_line(double x, double y, double a, double b, double w, const char *c) { need_window(); DrawLineEx(v2(x, y), v2(a, b), (float)w, color(c)); }
void dng_draw_heart(double x, double y, double size, const char *c) {   // two circles and a turned square
    need_window();
    Color k = color(c);
    float a = (float)(size * 0.5), d = a * 0.70711f;
    DrawRectanglePro((Rectangle){(float)x, (float)y, a * 2, a * 2}, v2(a, a), 45, k);
    DrawCircleV(v2(x - d, y - d), a, k);
    DrawCircleV(v2(x + d, y - d), a, k);
}
void dng_draw_text(const char *s, double x, double y, double size, const char *c) { need_window(); DrawText(s, (int)x, (int)y, (int)size, color(c)); }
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
