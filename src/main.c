// denic: command line driver.
#include "denic.h"
#include <errno.h>
#include <libgen.h>
#include <limits.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

Source sources[256];
static int nsources;
jmp_buf *trying;   // set while codegen tries something that may fail

void *xalloc(size_t n) { void *p = calloc(1, n ? n : 1); if (!p) { fputs("denic: out of memory\n", stderr); exit(1); } return p; }
char *fmt_str(const char *fmt, ...) {
    va_list a, b; va_start(a, fmt); va_copy(b, a);
    int n = vsnprintf(NULL, 0, fmt, a);
    char *s = xalloc((size_t)n + 1);
    vsnprintf(s, (size_t)n + 1, fmt, b);
    va_end(a); va_end(b);
    return s;
}
_Noreturn void error_at(Pos p, const char *fmt, ...) {
    if (trying) longjmp(*trying, 1);
    bool color = isatty(2);
    const char *red = color ? "\033[1;31m" : "", *off = color ? "\033[0m" : "";
    va_list ap; va_start(ap, fmt);
    fprintf(stderr, "%serror%s in %s, line %d: ", red, off, sources[p.file].name, p.line);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    const char *s = sources[p.file].text;
    for (int l = 1; s && *s && l < p.line; s++) if (*s == '\n') l++;
    if (s && p.line > 0) {
        int len = (int)strcspn(s, "\n");
        fprintf(stderr, "\n%5d | %.*s\n      | ", p.line, len, s);
        for (int i = 1; i < p.col && i <= len; i++) fputc(s[i - 1] == '\t' ? '\t' : ' ', stderr);
        fprintf(stderr, "%s^%s\n", red, off);
    }
    exit(1);
}
static char *read_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "denic: can't open %s: %s\n", path, strerror(errno)); exit(1); }
    size_t cap = 4096, n = 0, k; char *s = xalloc(cap);
    while ((k = fread(s + n, 1, cap - n - 1, f))) { n += k; if (cap - n < 2) { char *t = xalloc(cap * 2); memcpy(t, s, n); s = t; cap *= 2; } }
    if (ferror(f)) { fprintf(stderr, "denic: can't read %s\n", path); exit(1); }
    fclose(f);
    s[n] = 0;
    return s;
}
int load_source(const char *path, int from, Pos p) {
    if (from >= 0 && *path != '/') path = fmt_str("%s/%s", dirname(fmt_str("%s", sources[from].name)), path);
    if (from >= 0 && access(path, R_OK)) error_at(p, "can't open %s: %s", path, strerror(errno));
    char *real = realpath(path, NULL);
    for (int i = 0; real && i < nsources; i++) if (!strcmp(sources[i].real, real)) return -1;
    if (nsources == 256) error_at(p, "too many files");
    sources[nsources] = (Source){path, read_file(path), real ? real : path};
    return nsources++;
}
static int run(char **argv) {
    pid_t pid = fork();
    if (pid < 0) { perror("denic: fork"); return 1; }
    if (!pid) { execvp(argv[0], argv); fprintf(stderr, "denic: can't run %s: %s\n", argv[0], strerror(errno)); _exit(127); }
    int st;
    while (waitpid(pid, &st, 0) < 0) if (errno != EINTR) return 1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}
static char *tmp_dir, *tmp_obj, *tmp_exe;
static void cleanup(void) { unlink(tmp_obj); unlink(tmp_exe); rmdir(tmp_dir); }
static void usage(FILE *f) {
    fputs("DeniC, a math language where equations stay alive.\n\n"
          "  denic run file.denic [args]       compile and run\n"
          "  denic build file.denic [-o name]  make an executable\n"
          "  denic ir file.denic               show the LLVM IR\n"
          "  denic --love                      who this is for\n", f);
}
int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--love")) {
        puts("\n      **     **\n    ****** ******\n    *************\n     ***********\n       *******\n         ***\n          *\n\n"
             "  DeniC is named after Denisa.\n  Two variables, one bond: when one changes, so does the other.\n");
        return 0;
    }
    if (argc == 2 && (!strcmp(argv[1], "--help") || !strcmp(argv[1], "-h"))) { usage(stdout); return 0; }
    if (argc < 3) { usage(stderr); return 2; }
    bool do_run = !strcmp(argv[1], "run"), do_ir = !strcmp(argv[1], "ir");
    if (!do_run && !do_ir && strcmp(argv[1], "build")) { usage(stderr); return 2; }
    const char *out = NULL;
    if (do_run) ;   // everything after the file name goes to the program
    else if (argc == 5 && !strcmp(argv[3], "-o") && !do_ir) out = argv[4];
    else if (argc != 3) { usage(stderr); return 2; }
    int file = load_source(argv[2], -1, (Pos){0});

    char exe[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n < 0) { perror("denic"); return 1; }
    exe[n] = 0;
    const char *home = dirname(exe);

    static char dir[] = "/tmp/denic-XXXXXX";
    Program p = parse(file);
    if (do_ir) { codegen(&p, fmt_str("%s/runtime.bc", home), NULL, "/dev/stdout"); return 0; }
    if (!out) {
        char *base = basename(fmt_str("%s", argv[2])), *dot = strrchr(base, '.');
        if (dot && dot != base) *dot = 0; else base = fmt_str("%s.out", base);
        out = base;
    }
    if (!mkdtemp(dir)) { perror("denic: temporary folder"); return 1; }
    tmp_dir = dir; tmp_obj = fmt_str("%s/program.o", dir); tmp_exe = fmt_str("%s/program", dir);
    atexit(cleanup);   // also runs when codegen reports an error
    if (do_run) out = tmp_exe;
    LinkInfo li = codegen(&p, fmt_str("%s/runtime.bc", home), tmp_obj, NULL);
    char *a[64]; int k = 0;
    a[k++] = getenv("CC") ? getenv("CC") : "cc";
    a[k++] = "-o"; a[k++] = (char *)out; a[k++] = tmp_obj;
    if (li.game) { a[k++] = fmt_str("%s/game.o", home); a[k++] = "-L/usr/local/lib"; a[k++] = "-lraylib"; a[k++] = "-lGL"; a[k++] = "-lX11"; a[k++] = "-ldl"; }
    for (int i = 0; i < li.nlibs; i++) a[k++] = fmt_str("-l%s", li.libs[i]);
    a[k++] = "-lm"; a[k++] = "-lpthread"; a[k] = NULL;
    if (run(a)) { fputs("denic: linking failed\n", stderr); return 1; }
    if (!do_run) return 0;
    argv[2] = tmp_exe;
    return run(argv + 2);
}
