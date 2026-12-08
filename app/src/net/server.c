#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <stdint.h>
#include <stdbool.h>

#include <SDL.h>

#include "net/server.h"
#include "net/http.h"
#include "net/net.h"
#include "sys/log.h"
#include "sys/fs.h"
#include "sys/job.h"
#include "install/install.h"
#include "net/rpi.h"
#include "app.h"
#include "sys/goldhen.h"
#include "sys/config.h"
#include "sys/vfs.h"

#define PORT 8787

static volatile bool s_bound;
bool srv_bound(void) { return s_bound; }

static volatile int  s_keys[8];
static volatile int  s_key_head, s_key_tail;
static volatile bool s_shot;
static SDL_mutex *s_lock;
static char s_search[96];

bool srv_take_search(char *out, int sz)
{
    if (!s_lock) return false;
    SDL_LockMutex(s_lock);
    bool have = s_search[0] != 0;
    if (have) {   /* «+» и %XX из URL */
        int o = 0;
        for (const char *p = s_search; *p && o < sz - 1; p++) {
            if (*p == '+') out[o++] = ' ';
            else if (*p == '%' && p[1] && p[2]) { char h[3] = { p[1], p[2], 0 }; out[o++] = (char)strtol(h, NULL, 16); p += 2; }
            else out[o++] = *p;
        }
        out[o] = 0;
        s_search[0] = 0;
    }
    SDL_UnlockMutex(s_lock);
    return have;
}

enum { K_NONE = 0, K_UP, K_DOWN, K_OK, K_BACK, K_REFRESH, K_PREV, K_NEXT, K_L1, K_R1, K_SQUARE, K_L2, K_R2 };

static const struct { const char *name; int code; } KEYS[] = {
    { "up", K_UP }, { "down", K_DOWN }, { "ok", K_OK }, { "back", K_BACK },
    { "refresh", K_REFRESH }, { "prev", K_PREV }, { "next", K_NEXT }, { "left", K_PREV }, { "right", K_NEXT }, { "l", K_L1 }, { "r", K_R1 }, { "square", K_SQUARE }, { "l2", K_L2 }, { "r2", K_R2 },
};

int srv_take_key(void)
{
    if (s_key_head == s_key_tail) return 0;
    int k = s_keys[s_key_tail];
    s_key_tail = (s_key_tail + 1) % 8;
    return k;
}

bool srv_take_shot(void)
{
    if (!s_shot) return false;
    s_shot = false;
    return true;
}

static void reply(int fd, int code, const char *body)
{
    char hdr[256];
    int n = snprintf(hdr, sizeof hdr,
                     "HTTP/1.1 %d OK\r\nContent-Type: text/plain\r\nContent-Length: %u\r\n"
                     "Connection: close\r\n\r\n", code, (unsigned)strlen(body));
    send(fd, hdr, (size_t)n, 0);
    send(fd, body, strlen(body), 0);
}

/* ---- самообновление ---- */

/* Отдаёт PKG установщику RPI. Только файлы из /data/pkg и папки загрузок —
   сервер слушает всю локалку. Поддерживает Range: Bgft качает кусками и докачивает. */
#define MAX_FILES 32
static char *s_files[MAX_FILES];
static int s_files_n, s_files_next;

int srv_register_file(const char *path)
{
    SDL_LockMutex(s_lock);
    int id = -1;
    for (int i = 0; i < s_files_n; i++) if (s_files[i] && !strcmp(s_files[i], path)) id = i;
    if (id < 0) {
        if (s_files_n < MAX_FILES) id = s_files_n++;
        else { id = s_files_next; s_files_next = (s_files_next + 1) % MAX_FILES; }
        free(s_files[id]);
        s_files[id] = strdup(path);
    }
    SDL_UnlockMutex(s_lock);
    return id;
}

static bool allowed_path(const char *full)
{
    if (strstr(full, "..")) return false;
    if (!strncmp(full, "/data/pkg/", 10) || !strncmp(full, HUB_DOWNLOADS "/", sizeof HUB_DOWNLOADS)) return true;
    /* загрузки на внешнем диске: /mnt/usbN/ps4hub/downloads/... */
    return !strncmp(full, "/mnt/usb", 8) && strstr(full, "/ps4hub/downloads/") == full + 9;   /* "/mnt/usbN" — 9 символов */
}

static long long s_sent;   /* сколько байт файлов отдано установщику — по этому видно, что установка идёт */

long long srv_bytes_sent(void) { return __atomic_load_n(&s_sent, __ATOMIC_RELAXED); }

static void serve_file(int fd, const char *full, const char *req)
{
    /* /i/N — путь из реестра (сами зарегистрировали, может быть и на NAS); /pkg/ — только разрешённые каталоги */
    bool trusted = !strncmp(req, "GET /i/", 7) || !strncmp(req, "HEAD /i/", 8);
    VfsFile *fp = full[0] && (trusted || allowed_path(full)) ? vfs_open(full, VFS_READ, NULL, 0) : NULL;
    if (!fp) { reply(fd, 404, "no file\n"); return; }
    long long sz = vfs_fsize(fp);
    long long from = 0, to = sz - 1;
    bool range = false;
    const char *rg = strstr(req, "Range: bytes=");
    if (!rg) rg = strstr(req, "range: bytes=");
    if (rg) {
        rg += 13;
        char *e;
        long long a = strtoll(rg, &e, 10), b = -1;
        if (*e == '-' && e[1] >= '0' && e[1] <= '9') b = strtoll(e + 1, NULL, 10);
        if (e != rg && a < sz) { from = a; if (b >= a && b < sz) to = b; range = true; }
    }
    char hdr[400];
    int hn = range
        ? snprintf(hdr, sizeof hdr, "HTTP/1.1 206 Partial Content\r\nContent-Type: application/octet-stream\r\n"
                   "Accept-Ranges: bytes\r\nContent-Range: bytes %lld-%lld/%lld\r\nContent-Length: %lld\r\n"
                   "Connection: close\r\n\r\n", from, to, sz, to - from + 1)
        : snprintf(hdr, sizeof hdr, "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\n"
                   "Accept-Ranges: bytes\r\nContent-Length: %lld\r\nConnection: close\r\n\r\n", sz);
    send(fd, hdr, (size_t)hn, 0);
    if (strncmp(req, "HEAD", 4)) {
        enum { BUF = 1 << 20 };   /* было sizeof(указателя) = 8 байт за раз — отсюда ~1.6 МБ/с */
        char *buf = malloc(BUF);
        if (!buf) { vfs_close(fp); return; }
        int sndbuf = 1 << 20;
        setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof sndbuf);
        long long left = to - from + 1, total = left;
        Uint32 t0 = SDL_GetTicks(), rd = 0;   /* диагностика: кто тормозит установку — диск или потребитель */
        while (left > 0) {
            Uint32 tr = SDL_GetTicks();
            int rr = vfs_pread(fp, buf, left < BUF ? (int)left : BUF, to + 1 - left);
            rd += SDL_GetTicks() - tr;
            if (rr <= 0) break;
            size_t r = (size_t)rr;
            size_t off = 0;
            while (off < r) {
                int w = (int)send(fd, buf + off, r - off, 0);
                if (w <= 0) { left = 0; break; }
                off += (size_t)w;
                __atomic_add_fetch(&s_sent, w, __ATOMIC_RELAXED);
            }
            left -= (long long)r;
        }
        if (total > (4 << 20)) log_printf("srv sent %lldK in %ums (disk %ums)", (total - left) >> 10, SDL_GetTicks() - t0, rd);
        free(buf);
    }
    vfs_close(fp);
}

static int file_conn(void *ud)
{
    char **a = ud;  /* [0] — fd, [1] — путь, [2] — запрос */
    int fd = (int)(intptr_t)a[0];
    serve_file(fd, a[1], a[2]);
    close(fd);
    free(a[1]); free(a[2]); free(a);
    return 0;
}

static int srv_thread(void *ud)
{
    int srv = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);

    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons(PORT);
    sa.sin_addr.s_addr = htonl(INADDR_ANY);

    /* 8787 бывает занят другим homebrew-магазином — тогда RPI качал бы пакет у него и отвечал «Отказ» */
    if (bind(srv, (struct sockaddr *)&sa, sizeof sa) != 0) { log_printf("srv bind failed errno %d", errno); close(srv); return 0; }
    listen(srv, 8);
    s_bound = true;
    log_printf("srv listening %d", PORT);

    for (;;) {
        struct sockaddr_in peer;
        socklen_t plen = sizeof peer;
        int fd = accept(srv, (struct sockaddr *)&peer, &plen);
        if (fd < 0) continue;
        /* установка ходит сюда с самой консоли (127.0.0.1); чужие устройства сети — только в режиме отладки */
        if (!g_cfg.debug && peer.sin_addr.s_addr != htonl(INADDR_LOOPBACK)) {
            static Uint32 last;
            if (SDL_GetTicks() - last > 60000) { last = SDL_GetTicks(); log_printf("srv: отклонён %s — режим отладки выключен", inet_ntoa(peer.sin_addr)); }
            close(fd);
            continue;
        }
        net_nosigpipe(fd);

        char req[2048];
        int n = (int)recv(fd, req, sizeof req - 1, 0);
        if (n <= 0) { close(fd); continue; }
        req[n] = 0;

        char path[1200] = "", query[1200] = "";
        sscanf(req, "%*s %1199s", path);
        char *q = strchr(path, '?');
        if (q) { *q = 0; snprintf(query, sizeof query, "%s", q + 1); }

        log_printf("srv %s?%s", path, query);

        if (!strncmp(path, "/pkg/", 5) || !strncmp(path, "/i/", 3)) {
            char full[1200] = "";
            if (path[1] == 'p') snprintf(full, sizeof full, "/data/pkg/%s", path + 5);
            else {
                int id = atoi(path + 3);
                SDL_LockMutex(s_lock);
                if (id >= 0 && id < s_files_n) snprintf(full, sizeof full, "%s", s_files[id]);
                SDL_UnlockMutex(s_lock);
            }
            char **a = malloc(3 * sizeof *a);
            a[0] = (char *)(intptr_t)fd; a[1] = strdup(full); a[2] = strdup(req);
            SDL_Thread *t = thread_small(file_conn, "file", a);  /* RPI открывает несколько соединений сразу */
            if (t) SDL_DetachThread(t);
            else { file_conn(a); }
            continue;
        }
        if (!strcmp(path, "/shot")) { s_shot = true; reply(fd, 200, "shot\n"); }
        else if (!strcmp(path, "/key")) {
            char k[32] = "";
            char *v = strstr(query, "k=");
            if (v) sscanf(v + 2, "%31[a-z0-9]", k);
            int code = K_NONE;
            for (size_t i = 0; i < sizeof KEYS / sizeof KEYS[0]; i++)
                if (!strcmp(KEYS[i].name, k)) code = KEYS[i].code;
            s_keys[s_key_head] = code;
            s_key_head = (s_key_head + 1) % 8;
            reply(fd, 200, code ? "ok\n" : "unknown key\n");
        }
        else if (!strcmp(path, "/search")) {
            /* отладка: поиск без экранной клавиатуры; запрос передаём главному потоку */
            char *v = strstr(query, "q=");
            SDL_LockMutex(s_lock);
            if (v) snprintf(s_search, sizeof s_search, "%s", v + 2);
            SDL_UnlockMutex(s_lock);
            reply(fd, 200, "ok\n");
        }
        else reply(fd, 200, "ps4hub\n");
        close(fd);
    }
    return 0;
}

void srv_start(void)
{
    s_lock = SDL_CreateMutex();
    SDL_Thread *t = thread_big(srv_thread, "srv", NULL);
    if (t) SDL_DetachThread(t);
}
