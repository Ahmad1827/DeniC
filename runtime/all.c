// Single translation unit, compiled to LLVM bitcode and linked into every DeniC program.
#include "num.c"
#include "rt.c"
#include "data.c"
#include "art.c"
#include "image.c"
#include "bond.c"
#include <signal.h>

void denic_main(void);
static void on_segv(int sig) {
    (void)sig;
    static const char m[] = "DeniC stopped: ran out of stack space (does a function call itself forever?)\n";
    if (write(2, m, sizeof m - 1)) {}
    _exit(1);
}
int main(int argc, char **argv) {
    prog_argc = argc; prog_argv = argv;
    static char alt[65536];
    stack_t ss = {.ss_sp = alt, .ss_size = sizeof alt};
    sigaltstack(&ss, NULL);
    struct sigaction sa = {.sa_handler = on_segv, .sa_flags = SA_ONSTACK};
    sigaction(SIGSEGV, &sa, NULL);
    dn_init(__builtin_frame_address(0));
    denic_main();
    fflush(stdout);
    return 0;
}
