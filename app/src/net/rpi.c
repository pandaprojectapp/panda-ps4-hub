#include <stdio.h>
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
    for (int i = 0; i < n; i++) task_cmd("unregister_task", ids[i]);
}

static unsigned s_err;
unsigned rpi_last_error(void) { return s_err; }
static volatile int s_idle;
static volatile bool s_cancel;

void rpi_cancel(void) { s_cancel = true; }
int rpi_idle_sec(void) { return s_idle; }

int rpi_install(const char *local_path, void (*progress)(void *ud, int pct), void *ud,
                const char *done_path, long long size)
{
    s_err = 0;
    s_cancel = false;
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
