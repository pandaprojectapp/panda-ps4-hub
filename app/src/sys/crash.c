#define _GNU_SOURCE
/* Обработчик фатальных сигналов: регистры, кадры стека, метка базы для addr2line. */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <ucontext.h>

#include "sys/crash.h"
#include "app.h"

static int s_fd = -1;
static volatile sig_atomic_t s_in_crash;

static void put(const char *s) { if (s_fd >= 0) write(s_fd, s, strlen(s)); }

static void put_hex(const char *name, unsigned long v)
{
    char buf[64];
    int n = snprintf(buf, sizeof buf, "%s=0x%lx\n", name, v);
    if (s_fd >= 0) write(s_fd, buf, (size_t)n);
}

static void handler(int sig, siginfo_t *info, void *uctx)
{
    if (s_in_crash) _exit(128 + sig);
    s_in_crash = 1;
    char hdr[160];
    int n = snprintf(hdr, sizeof hdr, "\n=== CRASH sig=%d addr=%p ===\n", sig, info ? info->si_addr : NULL);
    if (s_fd >= 0) write(s_fd, hdr, (size_t)n);

    put_hex("CRASH_INIT", (unsigned long)(void *)crash_init);

    ucontext_t *uc = uctx;
    unsigned long rbp = 0;
    if (uc) {
        greg_t *g = uc->uc_mcontext.gregs;
        put_hex("RIP", (unsigned long)g[REG_RIP]);
        put_hex("RSP", (unsigned long)g[REG_RSP]);
        put_hex("RBP", (unsigned long)g[REG_RBP]);
        put_hex("RAX", (unsigned long)g[REG_RAX]);
        put_hex("RBX", (unsigned long)g[REG_RBX]);
        put_hex("RCX", (unsigned long)g[REG_RCX]);
        put_hex("RDX", (unsigned long)g[REG_RDX]);
        put_hex("RSI", (unsigned long)g[REG_RSI]);
        put_hex("RDI", (unsigned long)g[REG_RDI]);
        rbp = (unsigned long)g[REG_RBP];
    }

    /* цепочка frame pointer: [rbp] = сохранённый rbp, [rbp+8] = адрес возврата */
    put("--- frames ---\n");
    for (int i = 0; i < 40 && rbp >= 0x10000UL && (rbp & 7UL) == 0; i++) {
        unsigned long *fp = (unsigned long *)rbp;
        unsigned long next = fp[0], ret = fp[1];
        char line[48];
        int ln = snprintf(line, sizeof line, "#%02d 0x%lx\n", i, ret);
        if (s_fd >= 0) write(s_fd, line, (size_t)ln);
        if (next <= rbp || next - rbp > (8UL << 20)) break;
        rbp = next;
    }
    put("=== end ===\n");
    if (s_fd >= 0) fsync(s_fd);
    _exit(128 + sig);
}

void crash_init(void)
{
    /* Закрытый собеседником сокет даёт SIGPIPE на send(), и по умолчанию он молча убивает
       приложение (CE-34878-0 без дампа). RPI и пиры рвут соединения постоянно. */
    struct sigaction ign;
    memset(&ign, 0, sizeof ign);
    ign.sa_handler = SIG_IGN;   /* макрос раскрывается в __sa_handler.sa_handler */
    sigaction(SIGPIPE, &ign, NULL);

    s_fd = open(HUB_ROOT "/crash.txt", O_WRONLY | O_CREAT | O_APPEND, 0666);
    if (s_fd < 0) return;

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.__sa_handler.__sa_sigaction = (void (*)(int, struct __siginfo *, void *))handler;
    sa.sa_flags = SA_SIGINFO | SA_RESETHAND;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGABRT, &sa, NULL);
    sigaction(SIGILL, &sa, NULL);
    sigaction(SIGFPE, &sa, NULL);
    sigaction(SIGTRAP, &sa, NULL);
}
