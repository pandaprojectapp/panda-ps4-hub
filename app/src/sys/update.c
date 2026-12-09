#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <SDL.h>
#include <mbedtls/sha256.h>

#include "app.h"
#include "sys/update.h"
#include "sys/fs.h"
#include "sys/job.h"
#include "sys/log.h"
#include "net/http.h"
#include "net/net.h"

/* В каждом релизе лежит latest.txt:
     version=3.0.1
     pkg=PandaPS4Hub-3.0.1.pkg
     size=8323072
     sha256=<64 hex>
   /releases/latest/download/… GitHub сам перенаправляет на последний релиз. */
#define UPD_REPO   "https://github.com/pandaprojectapp/panda-ps4-hub/releases"
#define UPD_DIR    "/data/pkg"   /* отсюда PKG видит Package Installer GoldHEN */

static SDL_SpinLock s_lk;
static volatile UpdState s_state;
static volatile bool s_quiet;
static char s_ver[16], s_pkg[96], s_sha[65], s_msg[256], s_toast[256];
static long long s_size;
static volatile long long s_got;

static void set(UpdState st, const char *fmt, ...)
{
    char m[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(m, sizeof m, fmt, ap);
    va_end(ap);
    SDL_AtomicLock(&s_lk);
    snprintf(s_msg, sizeof s_msg, "%s", m);
    if (!s_quiet || st == UPD_AVAILABLE) snprintf(s_toast, sizeof s_toast, "%s", m);
    s_state = st;
    SDL_AtomicUnlock(&s_lk);
}

int upd_vercmp(const char *a, const char *b)
{
    for (int i = 0; i < 3; i++) {
        long x = strtol(a, (char **)&a, 10), y = strtol(b, (char **)&b, 10);
        if (x != y) return x < y ? -1 : 1;
        if (*a == '.') a++;
        if (*b == '.') b++;
    }
    return 0;
}

static bool field(const char *txt, const char *key, char *out, size_t n)
{
    size_t kl = strlen(key);
    for (const char *p = txt; p && *p; p = strchr(p, '\n') ? strchr(p, '\n') + 1 : NULL) {
        if (strncmp(p, key, kl) || p[kl] != '=') continue;
        p += kl + 1;
        size_t l = strcspn(p, "\r\n");
        if (!l || l >= n) return false;
        memcpy(out, p, l);
        out[l] = 0;
        return true;
    }
    return false;
}

static int check_job(void *arg)
{
    (void)arg;
    char *txt = NULL;
    size_t len = 0;
    int st = http_get_mem(UPD_REPO "/latest/download/latest.txt", &txt, &len, 4096);
    char ver[16], pkg[96], sha[65], size[24];
    if (st != 200 || !txt) {
        char why[256] = "";
        if (st < 0) net_why("https://github.com", why, sizeof why);
        else snprintf(why, sizeof why, "сервер ответил %d", st);
        set(UPD_ERROR, "Не удалось проверить: %s", why);
    } else if (!field(txt, "version", ver, sizeof ver) || !field(txt, "pkg", pkg, sizeof pkg) ||
               !field(txt, "sha256", sha, sizeof sha) || !field(txt, "size", size, sizeof size) ||
               strlen(sha) != 64 || strspn(sha, "0123456789abcdef") != 64 ||
               strchr(pkg, '/') || strstr(pkg, "..") || strspn(ver, "0123456789.") != strlen(ver)) {
        set(UPD_ERROR, "Файл версии на сервере повреждён");
    } else if (upd_vercmp(ver, APP_VERSION) <= 0) {
        set(UPD_LATEST, "Последняя версия");
    } else {
        SDL_AtomicLock(&s_lk);
        snprintf(s_ver, sizeof s_ver, "%s", ver);
        snprintf(s_pkg, sizeof s_pkg, "%s", pkg);
        snprintf(s_sha, sizeof s_sha, "%s", sha);
        s_size = atoll(size);
        SDL_AtomicUnlock(&s_lk);
        set(UPD_AVAILABLE, "Доступна версия %s — Настройки → Обновление", ver);
    }
    log_printf("update check: http %d, state %d", st, (int)s_state);
    free(txt);
    return 0;
}

typedef struct { FILE *f; mbedtls_sha256_context sha; } Sink;

static int sink(void *ud, const char *data, size_t len)
{
    Sink *s = ud;
    if (fwrite(data, 1, len, s->f) != len) return -1;
    mbedtls_sha256_update_ret(&s->sha, (const unsigned char *)data, len);
    s_got += (long long)len;
    return 0;
}

static int download_job(void *arg)
{
    (void)arg;
    char url[256], path[160], part[168];
    snprintf(url, sizeof url, UPD_REPO "/download/v%s/%s", s_ver, s_pkg);
    snprintf(path, sizeof path, UPD_DIR "/%s", s_pkg);
    snprintf(part, sizeof part, "%s.part", path);
    fs_mkdir_p(UPD_DIR);
    Sink s = { fs_open(part, "wb"), { 0 } };
    if (!s.f) { set(UPD_ERROR, "Не создать файл в " UPD_DIR); return 0; }
    mbedtls_sha256_init(&s.sha);
    mbedtls_sha256_starts_ret(&s.sha, 0);
    size_t got = 0;
    int st = http_get_stream(url, sink, &s, &got);
    bool wr = fflush(s.f) == 0;
    fclose(s.f);
    unsigned char h[32];
    char hex[65];
    mbedtls_sha256_finish_ret(&s.sha, h);
    mbedtls_sha256_free(&s.sha);
    for (int i = 0; i < 32; i++) snprintf(hex + i * 2, 3, "%02x", h[i]);
    log_printf("update download %s: http %d, %lld байт", url, st, s_got);

    if (st != 200 || !wr) {
        char why[256] = "";
        if (!wr) snprintf(why, sizeof why, "не записался файл — проверьте свободное место");
        else if (st < 0) net_why("https://github.com", why, sizeof why);
        else snprintf(why, sizeof why, "сервер ответил %d", st);
        set(UPD_ERROR, "Не скачалось: %s", why);
    } else if (s_got != s_size || strcmp(hex, s_sha)) {
        set(UPD_ERROR, "Файл скачался с ошибкой — попробуйте ещё раз");
    } else {
        fs_remove(path);
        if (rename(part, path) == 0) {
            set(UPD_DONE, "Скачано: %s · GoldHEN → Package Installer", path);
            return 0;
        }
        set(UPD_ERROR, "Не переименовать файл в " UPD_DIR);
    }
    fs_remove(part);
    return 0;
}

static void run(SDL_ThreadFunction fn, UpdState st)
{
    s_state = st;
    SDL_Thread *t = thread_big(fn, "update", NULL);   /* большой стек: TLS-рукопожатие */
    if (t) SDL_DetachThread(t);
    else set(UPD_ERROR, "Не хватило памяти на поток — перезапустите приложение");
}

void upd_check(bool quiet)
{
    if (s_state == UPD_CHECKING || s_state == UPD_DOWNLOADING) return;
    s_quiet = quiet;
    run(check_job, UPD_CHECKING);
}

void upd_download(void)
{
    if (s_state != UPD_AVAILABLE && !(s_state == UPD_ERROR && s_size > 0)) return;
    s_quiet = false;
    s_got = 0;
    run(download_job, UPD_DOWNLOADING);
}

UpdState upd_state(void) { return s_state; }

void upd_text(char *out, int n)
{
    SDL_AtomicLock(&s_lk);
    switch (s_state) {
    case UPD_IDLE:        snprintf(out, (size_t)n, "Версия %s · ✕ проверить", APP_VERSION); break;
    case UPD_CHECKING:    snprintf(out, (size_t)n, "Проверяю…"); break;
    case UPD_LATEST:      snprintf(out, (size_t)n, "У вас последняя версия %s", APP_VERSION); break;
    case UPD_AVAILABLE:   snprintf(out, (size_t)n, "Есть %s · ✕ скачать (%.1f МБ)", s_ver, (double)s_size / 1048576.0); break;
    case UPD_DONE:        snprintf(out, (size_t)n, "Скачано в " UPD_DIR " ✓"); break;
    case UPD_DOWNLOADING: snprintf(out, (size_t)n, "Скачиваю %s… %d%%", s_ver, s_size > 0 ? (int)(s_got * 100 / s_size) : 0); break;
    default:              snprintf(out, (size_t)n, "%s", s_msg); break;
    }
    SDL_AtomicUnlock(&s_lk);
}

const char *upd_poll(void)
{
    static char m[256];
    SDL_AtomicLock(&s_lk);
    bool has = s_toast[0] != 0;
    if (has) { snprintf(m, sizeof m, "%s", s_toast); s_toast[0] = 0; }
    SDL_AtomicUnlock(&s_lk);
    return has ? m : NULL;
}
