#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <SDL.h>
#include <orbis/libkernel.h>

#include "sys/goldhen.h"
#include "sys/log.h"

/* GoldHEN_Plugins_SDK: sys_sdk_cmd(cmd, data) = syscall(500, cmd, data) через непрямой syscall 0 */
#define GH_CMD_VERSION     0
#define GH_CMD_JAILBREAK   2
#define GH_CMD_UNJAILBREAK 3

struct jailbreak_backup {
    uint32_t cr_uid, cr_ruid, cr_rgid, cr_groups;
    uint64_t cr_paid;
    uint64_t cr_caps[2];
    void *cr_prison;
    void *fd_cdir, *fd_jdir, *fd_rdir;
};

static long sdk_cmd(long cmd, void *data)
{
    long ret, nr = 500;
    unsigned char err;
    __asm__ volatile("xorl %%r10d, %%r10d\n\tsyscall\n\tsetc %1"
                     : "=a"(ret), "=r"(err), "+D"(nr), "+S"(cmd), "+d"(data)
                     : "a"(0L)
                     : "rcx", "r8", "r9", "r10", "r11", "memory", "cc");
    return err ? -ret : ret;
}

static SDL_SpinLock s_gh_init;
static SDL_mutex *s_lock;
static struct jailbreak_backup s_jb;
static int s_ok = -1;   /* -1 — не проверяли, 0 — GoldHEN SDK нет, 1 — есть */

bool gh_enter(void)
{
    SDL_AtomicLock(&s_gh_init);
    if (!s_lock) s_lock = SDL_CreateMutex();
    SDL_AtomicUnlock(&s_gh_init);
    if (s_ok == 0) return false;
    SDL_LockMutex(s_lock);
    memset(&s_jb, 0, sizeof s_jb);
    long rc = sdk_cmd(GH_CMD_JAILBREAK, &s_jb);
    if (s_ok < 0) {
        long ver = sdk_cmd(GH_CMD_VERSION, NULL);
        log_printf("goldhen sdk version 0x%lx, jailbreak rc=%ld", ver, rc);
        s_ok = rc == 0;
    }
    if (rc != 0) { SDL_UnlockMutex(s_lock); return false; }
    return true;
}

void gh_leave(void)
{
    long rc = sdk_cmd(GH_CMD_UNJAILBREAK, &s_jb);
    if (rc != 0) log_printf("goldhen unjailbreak rc=%ld", rc);
    SDL_UnlockMutex(s_lock);
}

int sysctlbyname(const char *name, void *oldp, size_t *oldlenp, const void *newp, size_t newlen);

/* Версия GoldHEN: SDK отдаёт только свою (1.00), поэтому ищем баннер «GoldHEN vX.Y…» в журнале ядра.
   Журнал кольцевой — после долгой работы баннер мог уехать, тогда показываем версию SDK. */
const char *gh_version(void)
{
    static char ver[48];
    static bool done;
    if (done) return ver;
    done = true;
    if (!gh_enter()) return ver;   /* GoldHEN нет — пустая строка */
    long sdk = sdk_cmd(GH_CMD_VERSION, NULL);
    if (sdk < 0) sdk = -sdk;   /* GoldHEN возвращает версию с флагом переноса */
    size_t n = 0;
    char *buf = NULL;
    if (sysctlbyname("kern.msgbuf", NULL, &n, NULL, 0) == 0 && n && (buf = malloc(n + 1)) &&
        sysctlbyname("kern.msgbuf", buf, &n, NULL, 0) == 0) {
        buf[n] = 0;
        for (char *p = buf; (p = strstr(p, "GoldHEN")); p += 7) {
            char *v = p + 7;
            while (*v == ' ' || *v == 'v' || *v == 'V') v++;
            if (*v < '0' || *v > '9') continue;
            int k = 0;
            while (k < (int)sizeof ver - 1 && v[k] && v[k] != ' ' && v[k] != '\n' && v[k] != '\r' && v[k] != ']') { ver[k] = v[k]; k++; }
            ver[k] = 0;
        }
    }
    log_printf("goldhen: msgbuf %zu байт, версия '%s', sdk 0x%lx", n, ver, sdk);
    free(buf);
    gh_leave();
    if (!ver[0]) snprintf(ver, sizeof ver, "SDK %ld.%02ld", (sdk >> 8) & 0xff, sdk & 0xff);
    return ver;
}

void gh_notify(const char *text)
{
    OrbisNotificationRequest req;
    memset(&req, 0, sizeof req);
    req.type = NotificationRequest;
    req.targetId = -1;
    snprintf(req.message, sizeof req.message, "%s", text);
    sceKernelSendNotificationRequest(0, &req, sizeof req, 0);
}
