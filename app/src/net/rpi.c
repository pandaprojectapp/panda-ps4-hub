#include <stdio.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <SDL.h>

#include "net/rpi.h"
#include "net/net.h"
#include "net/http.h"
#include "net/server.h"
#include "sys/goldhen.h"
#include <dirent.h>
#include <sys/stat.h>
#include "sys/log.h"
#include "sys/fs.h"
#include "app.h"
#include <orbis/libkernel.h>
#include <orbis/Sysmodule.h>
#include "sys/vfs.h"

#define RPI_PORT 12800
#define BINLOADER_PORT 9090
#define RPI_PAYLOAD HUB_ROOT "/rpi.bin"

static int tcp_probe(int port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct timeval tv = { 2, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)port);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int rc = connect(fd, (struct sockaddr *)&sa, sizeof sa);
    close(fd);
    return rc == 0 ? 0 : -1;
}

bool rpi_running(void)
{
    return tcp_probe(RPI_PORT) == 0;
}

/* Копия payload из /app0 в HUB_ROOT; обновляем, если сборка привезла другую (например, переведённую). */
static void sync_payload(void)
{
    size_t n = 0, m = 0;
    char *d = fs_read_file("/app0/assets/rpi.bin", &n);
    if (!d) { log_printf("rpi.bin нет в app0"); return; }
    char *old = fs_read_file(RPI_PAYLOAD, &m);
    if (!old || m != n || memcmp(old, d, n)) { fs_write_file(RPI_PAYLOAD, d, n); log_printf("rpi.bin обновлён"); }
    free(old);
    free(d);
}

static int send_payload(void)
{
    sync_payload();
    size_t n = 0;
    char *d = fs_read_file(RPI_PAYLOAD, &n);
    if (!d) return -1;

    int fd = net_connect("127.0.0.1", BINLOADER_PORT, 3000);
    if (fd < 0) { free(d); log_printf("BinLoader закрыт"); return -2; }

    size_t sent = 0;
    while (sent < n) {
        int r = (int)send(fd, d + sent, n - sent, 0);
        if (r <= 0) break;
        sent += (size_t)r;
    }
    free(d);
    char buf[64] = { 0 };
    recv(fd, buf, sizeof buf - 1, 0);
    close(fd);
    log_printf("payload sent %zu: %s", sent, buf);
    return sent == n ? 0 : -3;
}

static int load_inprocess(void)
{
    sync_payload();
    int h = sceKernelLoadStartModule(RPI_PAYLOAD, 0, NULL, 0, NULL, NULL);
    log_printf("load payload in-process: 0x%x", (unsigned)h);
    return h > 0 ? 0 : -1;
}

int rpi_ensure(void)
{
    if (rpi_running()) return 0;
    if (load_inprocess() == 0) {
        for (int i = 0; i < 20; i++) { usleep(200000); if (rpi_running()) return 0; }
    }
    int rc = send_payload();
    if (rc != 0) return rc;
    for (int i = 0; i < 40; i++) {
        usleep(250000);
        if (rpi_running()) return 0;
    }
    return -4;
}

static long long num_field(const char *json, const char *name)
{
    char key[32];
    snprintf(key, sizeof key, "\"%s\":", name);
    const char *p = strstr(json, key);
    if (!p) return -1;
    p += strlen(key);
    while (*p == ' ' || *p == '"') p++;
    return strtoll(p, NULL, 0);   /* RPI отдаёт и 0x…, и десятичные */
}

/* RPI забирает файл у нашего сервера по короткому URL без спецсимволов:
   в именах раздач пробелы и скобки, а декодирует ли RPI %-кодировку — неизвестно. */
static void install_query(const char *local_path, char *q, size_t sz)
{
    snprintf(q, sz, "http://127.0.0.1:%d/install?url=http://127.0.0.1:8787/i/%d.pkg",
             RPI_PORT, srv_register_file(local_path));
}

/* Размер файла на «настоящей» ФС (нужен выход из песочницы); -1 — нет файла. */
static long long real_size(const char *path)
{
    return fs_size(path);
}

/* Команда задаче загрузчика. RPI читает task_id только из JSON в теле POST — из строки запроса не берёт. */
static bool task_cmd(const char *cmd, int task)
{
    char u[120], body[40];
    snprintf(u, sizeof u, "http://127.0.0.1:%d/%s", RPI_PORT, cmd);
    snprintf(body, sizeof body, "{\"task_id\":%d}", task);
    char *b = NULL; size_t l = 0;
    int st = http_post_mem(u, body, &b, &l, 4096);
    bool ok = st == 200 && b && strstr(b, "\"success\"");
    log_printf("rpi: %s %d -> %d %s", cmd, task, st, b ? b : "");
    free(b);
    return ok;
}

static int (*s_unreg)(int);   /* снятие задачи напрямую через BGFT, когда служба поднята */

/* Задачи загрузчика, где лежит пакет ровно такого размера: имя каталога — номер задачи в hex. */
static void unregister_stale(long long size)
{
    int ids[16], n = 0;
    if (!gh_enter()) return;
    DIR *d = opendir("/user/bgft/task");
    struct dirent *e;
    static const char *const names[] = { "app.pkg", "patch.pkg", "ac.pkg" };
    while (d && (e = readdir(d)) && n < 16) {
        if (e->d_name[0] == '.') continue;
        for (int k = 0; k < 3; k++) {
            char p[160];
            snprintf(p, sizeof p, "/user/bgft/task/%s/%s", e->d_name, names[k]);
            if (real_size(p) == size) { ids[n++] = (int)strtol(e->d_name, NULL, 16); break; }
        }
    }
    if (d) closedir(d);
    gh_leave();
    for (int i = 0; i < n; i++) {
        if (s_unreg && gh_enter()) { log_printf("bgft: снимаем задачу %d -> 0x%x", ids[i], (unsigned)s_unreg(ids[i])); gh_leave(); }
        else task_cmd("unregister_task", ids[i]);
    }
}

static unsigned s_err;
unsigned rpi_last_error(void) { return s_err; }
static volatile int s_idle;
static volatile bool s_cancel;

void rpi_cancel(void) { s_cancel = true; }
int rpi_idle_sec(void) { return s_idle; }

/* ---- установка прямо из файла (как Debug Settings → Package Installer) ----
   PS4 сама читает PKG с диска консоли или USB. Через HTTP-отдачу установщику (RPI) установка
   шла 7–17 МБ/с: мы читали файл с того же диска, куда PS4 пишет игру. */
typedef struct {   /* OrbisBgftDownloadParamEx; packageSize 64-битный — смещение slot то же */
    int32_t userId, entitlementType;
    const char *id, *contentUrl, *contentExUrl, *contentName, *iconPath, *skuId;
    int32_t option;
    const char *playgoScenarioId, *releaseDate, *packageType, *packageSubType;
    uint64_t packageSize;
    uint32_t slot;
} BgftParam;
typedef struct { uint32_t bits; int32_t err; uint64_t len, done, len_total, done_total; uint32_t n, ntotal, rest, rest_total; int32_t prep, copy; } BgftProg;
_Static_assert(sizeof(BgftParam) == 112 && offsetof(BgftParam, slot) == 104, "BGFT ABI");
_Static_assert(sizeof(BgftProg) == 64, "BGFT progress ABI");

static void *bgft(const char *sym)
{
    static int h;
    if (h <= 0) {
        const char *mod = "/system/common/lib/libSceBgft.sprx";
        sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_BGFT);
        h = (int)sceKernelLoadStartModule(mod, 0, NULL, 0, NULL, NULL);
        if (h <= 0 && gh_enter()) { h = (int)sceKernelLoadStartModule(mod, 0, NULL, 0, NULL, NULL); gh_leave(); }
        if (h <= 0) { log_printf("bgft: module 0x%x", (unsigned)h); h = -1; return NULL; }
        int (*init)(void *) = NULL;
        sceKernelDlsym(h, "sceBgftServiceIntInit", (void **)&init);
        static struct { void *heap; size_t sz; } ip;
        if (!ip.heap) { ip.sz = 1 << 20; ip.heap = calloc(1, ip.sz); }
        int rc = init ? init(&ip) : -1;
        log_printf("bgft: init 0x%x", (unsigned)rc);   /* 0x80990001 — уже инициализирован, не страшно */
        if (init && rc < 0 && rc != (int)0x80990001 && gh_enter()) {   /* 0x80990050 — не хватает прав приложения */
            rc = init(&ip);
            gh_leave();
            log_printf("bgft: init вне песочницы 0x%x", (unsigned)rc);
        }
    }
    void *f = NULL;
    if (h > 0) sceKernelDlsym(h, sym, &f);
    if (!f) log_printf("bgft: нет %s", sym);
    return f;
}

/* -1 — не получилось зарегистрировать (тогда ставим по-старому, через RPI). */
static int bgft_install(const char *path, const char *cid, const char *cat, long long size,
                        void (*progress)(void *ud, int pct), void *ud, const char *done_path)
{
    int (*reg)(BgftParam *, int *) = bgft("sceBgftServiceIntDownloadRegisterTaskByStorageEx");
    int (*start)(int) = bgft("sceBgftServiceDownloadStartTask");
    int (*prog)(int, BgftProg *) = bgft("sceBgftServiceDownloadGetProgress");
    int (*stop)(int) = bgft("sceBgftServiceIntDownloadStopTask");
    int (*unreg)(int) = bgft("sceBgftServiceIntDownloadUnregisterTask");
    if (!reg || !start || !prog || !unreg) return -1;
    /* поля — как у Itemzflow/FPKGi: остальное система берёт из самого файла. /data — псевдоним
       для приложений, установщик принимает только настоящий путь /user/data (иначе 0x80990002). */
    char real[1100];
    snprintf(real, sizeof real, !strncmp(path, "/data/", 6) ? "/user%s" : "%s", path);
    BgftParam p = { .entitlementType = 5, .id = "", .contentUrl = real, .contentName = cid,
                    .iconPath = "/update/fakepic.png", .option = 0x10000 /* DISABLE_CDN_QUERY_PARAM */,
                    .playgoScenarioId = "0" };
    /* служба пускает только с правами системы (иначе 0x80990007): каждый вызов — в коротком окне GoldHEN */
    s_unreg = unreg;
    int task = -1, rc = -1;
    if (gh_enter()) { rc = reg(&p, &task); gh_leave(); }
    if (rc == (int)0x80990015 || rc == (int)0x80990086) {   /* висит прошлая попытка этого пакета */
        int (*find)(const char *, int, int *) = bgft("sceBgftServiceIntDownloadFindActiveTask");
        int sub = !strncmp(cat, "gp", 2) ? 8 : !strncmp(cat, "ac", 2) ? 7 : 6;   /* GAME_PATCH / GAME_AC / GAME */
        int old = -1;
        if (find && gh_enter()) {
            if (find(cid, sub, &old) == 0 && old >= 0) log_printf("bgft: снимаем прошлую задачу %d -> 0x%x", old, (unsigned)unreg(old));
            gh_leave();
        }
        if (old < 0) unregister_stale(size);
        if (gh_enter()) { rc = reg(&p, &task); gh_leave(); }
    }
    log_printf("bgft: register %s -> 0x%x task %d", real, (unsigned)rc, task);
    if (rc != 0 || task < 0) { s_err = (unsigned)rc; return -1; }
    if (gh_enter()) { rc = start(task); gh_leave(); }
    if (rc != 0) {
        log_printf("bgft: start 0x%x", (unsigned)rc);
        if (gh_enter()) { unreg(task); gh_leave(); }
        s_err = (unsigned)rc;
        return -1;
    }

    long long last = -1;
    int idle = 0;
    for (;;) {
        s_idle = idle;
        if (idle >= 3600) break;
        sleep(1);
        if (s_cancel) {
            if (gh_enter()) { if (stop) stop(task); unreg(task); gh_leave(); }
            s_idle = 0;
            return -18;
        }
        long long have = 0;
        BgftProg g;
        memset(&g, 0, sizeof g);
        int pr = -1;
        if (gh_enter()) {
            have = real_size(done_path);
            if (have < size) { char ext[300]; snprintf(ext, sizeof ext, "/mnt/ext0%s", done_path); long long e = real_size(ext); if (e > have) have = e; }
            pr = prog(task, &g);
            gh_leave();
        }
        if (have >= size && size > 0) { s_idle = 0; if (progress) progress(ud, 100); log_printf("bgft: установлено %s", done_path); return 0; }
        if (pr == 0) {
            if (g.err) {   /* на прошивках, где мы этот способ не проверяли, — пробуем старый */
                log_printf("bgft: ошибка установки 0x%x — ставим через RPI", (unsigned)g.err);
                if (gh_enter()) { unreg(task); gh_leave(); }
                s_idle = 0;
                return -1;
            }
            long long cur = (long long)g.done_total + g.prep + g.copy;
            if (cur != last) { last = cur; idle = 0; } else idle++;
            if (progress && g.len_total) progress(ud, (int)((unsigned long long)g.done_total * 99 / g.len_total));
        } else idle++;
    }
    s_idle = 0;
    log_printf("bgft: нет движения %d мин", idle / 60);
    return -14;
}

int rpi_install(const char *local_path, void (*progress)(void *ud, int pct), void *ud,
                const char *done_path, long long size, const char *cid, const char *cat)
{
    s_err = 0;
    s_cancel = false;
    if (!vfs_is_net(local_path)) {   /* NAS — только через HTTP: системе нужен путь на консоли */
        int b = bgft_install(local_path, cid, cat, size, progress, ud, done_path);
        if (b != -1) return b;
        log_printf("bgft не вышло — ставим через RPI");
        s_err = 0;
    }
    int e = rpi_ensure();
    if (e) return e == -2 ? -10 : -17;   /* -2 — BinLoader закрыт; иначе payload не поднялся */

    /* уже стоит ровно этот пакет — повторная установка только застрянет в очереди */
    if (gh_enter()) {
        long long have = real_size(done_path);
        gh_leave();
        if (have == size && size > 0) { log_printf("rpi: %s уже установлен", done_path); if (progress) progress(ud, 100); return 0; }
    }

    if (!srv_bound()) { log_printf("rpi: порт 8787 занят другой программой"); return -15; }

    char q[3400];
    install_query(local_path, q, sizeof q);

    int task = -1;
    for (int attempt = 0; attempt < 2 && task < 0; attempt++) {
        char *body = NULL;
        size_t len = 0;
        int st = http_get_mem(q, &body, &len, 8192);
        if (st != 200 || !body) { log_printf("rpi install %d %s", st, body ? body : ""); free(body); return -11; }
        task = (int)num_field(body, "task_id");
        if (task < 0) {
            long long ec = num_field(body, "error");
            if (ec != -1) s_err = (unsigned)ec;
            log_printf("rpi install: %s", body);
            /* 0x80990015: этот пакет уже числится за старой задачей загрузчика (прошлая попытка) —
               снимаем такие задачи и пробуем ещё раз */
            if (attempt == 0) unregister_stale(size);
        }
        free(body);
    }
    /* 0x80990015 — пакет застрял в очереди «Загрузки» PS4; другие отказы так не называем:
       «Отказ» 0x80990004 был, когда порт 8787 держала чужая программа */
    if (task < 0) return s_err == 0x80990015 ? -12 : -13;

    char u[200];
    snprintf(u, sizeof u, "http://127.0.0.1:%d/start_task?task_id=%d", RPI_PORT, task);
    char *rb = NULL; size_t rl = 0;
    http_get_mem(u, &rb, &rl, 4096);
    free(rb);

    /* Файл задачи загрузчика PS4 создаётся сразу полного размера, поэтому движение и процент
       считаем по байтам, которые наш сервер реально отдал установщику. */
    long long sent0 = srv_bytes_sent(), last = -1, have = 0;
    int idle = 0;
    /* Установщик PS4 надолго замолкает посреди установки и потом продолжает: у Dead Nation (2 ГБ) пауза
       была 8 минут, у RDR2 (85 ГБ) — после первых 5 %. Поэтому ждём час; не начал за 10 минут — не начнёт. */
    for (;;) {
        s_idle = idle;
        long long moved = srv_bytes_sent() - sent0;
        if (idle >= (moved == 0 && have <= 0 ? 600 : 3600)) break;
        sleep(1);
        if (s_cancel) {   /* снимаем задачу, чтобы не висела в Уведомления → Загрузки */
            task_cmd("stop_task", task);
            task_cmd("unregister_task", task);
            s_idle = 0;
            return -18;
        }
        if (gh_enter()) {
            have = real_size(done_path);
            if (have < size) {   /* в настройках PS4 место установки — расширенное хранилище */
                char ext[300];
                snprintf(ext, sizeof ext, "/mnt/ext0%s", done_path);
                long long e = real_size(ext);
                if (e > have) have = e;
            }
            gh_leave();
        }
        if (have >= size && size > 0) { s_idle = 0; if (progress) progress(ud, 100); log_printf("rpi: установлено %s", done_path); return 0; }
        long long sent = srv_bytes_sent() - sent0;
        if (sent + have != last) { last = sent + have; idle = 0; } else idle++;
        long long cur = sent > have ? sent : have;
        if (cur > size) cur = size;
        if (progress && size > 0 && cur > 0) progress(ud, (int)(cur * 99 / size));
    }
    s_idle = 0;
    long long sent = srv_bytes_sent() - sent0;
    log_printf("rpi: нет движения %d мин (отдано %lld, на диске %lld из %lld)", idle / 60, sent, have, size);
    return sent == 0 && have <= 0 ? -16 : -14;
}
