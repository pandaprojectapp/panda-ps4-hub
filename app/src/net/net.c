#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <SDL.h>
#include <errno.h>
#include <unistd.h>
#include <netdb.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <fcntl.h>
#include <sys/select.h>
#include <arpa/inet.h>
#include <orbis/Net.h>
#include <orbis/NetCtl.h>

#include "net/net.h"
#include "net/url.h"
#include "net/tls.h"
int http_global_init(int memid);
#include "sys/log.h"

static int s_pool = -1;

bool net_init(void)
{
    int rc = sceNetInit();
    log_printf("sceNetInit=%d", rc);
    log_printf("netctl=%d", sceNetCtlInit());

    tls_global_init();
    s_pool = sceNetPoolCreate("ps4hub", 1024 * 1024, 0);
    log_printf("netpool=%d", s_pool);
    http_global_init(s_pool);
    return rc == 0;
}

static bool dns_lookup(const char *host, unsigned *addr_be)
{
    const char *servers[5];
    int nsrv = 0;
    OrbisNetCtlInfo info;
    memset(&info, 0, sizeof info);
    if (sceNetCtlGetInfo(ORBIS_NET_CTL_INFO_PRIMARY_DNS, &info) == 0 && info.primary_dns[0])
        servers[nsrv++] = strdup(info.primary_dns);
    memset(&info, 0, sizeof info);
    if (sceNetCtlGetInfo(ORBIS_NET_CTL_INFO_SECONDARY_DNS, &info) == 0 && info.secondary_dns[0])
        servers[nsrv++] = strdup(info.secondary_dns);
    /* DNS консоли (роутер/провайдер) — первым. Запасные — только если он не ответил или отказал
       (у HEN-DNS бывает REFUSED): Яндекс работает в РФ, Cloudflare — за её пределами. */
    servers[nsrv++] = strdup("77.88.8.8");
    servers[nsrv++] = strdup("1.1.1.1");

    unsigned char q[512];
    int n = 0;
    uint16_t txid = (uint16_t)(rand() ^ (SDL_GetTicks() << 4));
    q[n++] = (unsigned char)(txid >> 8); q[n++] = (unsigned char)(txid & 0xff);
    q[n++] = 0x01; q[n++] = 0x00;
    q[n++] = 0; q[n++] = 1; q[n++] = 0; q[n++] = 0; q[n++] = 0; q[n++] = 0; q[n++] = 0; q[n++] = 0;
    const char *p = host;
    while (*p) {
        const char *dot = strchr(p, '.');
        size_t len = dot ? (size_t)(dot - p) : strlen(p);
        if (len > 63 || n + (int)len + 6 > (int)sizeof q) goto done;
        q[n++] = (unsigned char)len;
        memcpy(q + n, p, len);
        n += (int)len;
        if (!dot) break;
        p = dot + 1;
    }
    q[n++] = 0;
    q[n++] = 0; q[n++] = 1;   /* A */
    q[n++] = 0; q[n++] = 1;   /* IN */

    for (int si = 0; si < nsrv; si++) {
    const char *srv = servers[si];
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) continue;
    struct timeval tv = { 4, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);

    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons(53);
    inet_aton(srv, &sa.sin_addr);

    int snd = (int)sendto(fd, q, (size_t)n, 0, (struct sockaddr *)&sa, sizeof sa);
    unsigned char r[1024];
    int rl = snd < 0 ? -1 : (int)recv(fd, r, sizeof r, 0);
    log_printf("dns %s @%s send=%d recv=%d", host, srv, snd, rl);
    close(fd);
    if (rl < 12 || r[0] != q[0] || r[1] != q[1] || (r[3] & 15) != 0) continue;

    int an = (r[6] << 8) | r[7];
    int off = 12;
    while (off < rl && r[off]) { if ((r[off] & 0xC0) == 0xC0) { off += 2; break; } off += r[off] + 1; }
    if (off < rl && !r[off]) off++;
    off += 4;

    for (int i = 0; i < an && off < rl; i++) {
        if ((r[off] & 0xC0) == 0xC0) { if (off + 2 > rl) break; off += 2; }
        else { while (off < rl && r[off]) off += r[off] + 1; if (off >= rl) break; off++; }
        if (off + 10 > rl) break;
        int type = (r[off] << 8) | r[off + 1];
        int rdlen = (r[off + 8] << 8) | r[off + 9];
        off += 10;
        if (rdlen < 0 || off + rdlen > rl) break;
        if (type == 1 && rdlen == 4) {
            memcpy(addr_be, r + off, 4);
            for (int z = 0; z < nsrv; z++) free((void *)servers[z]);
            return true;
        }
        off += rdlen;
    }
    }
done:
    for (int z = 0; z < nsrv; z++) free((void *)servers[z]);
    return false;
}

static SDL_SpinLock s_dns_lock;
static char s_cache_host[8][128];
static unsigned s_cache_addr[8];
static int s_cache_n;

bool net_resolve(const char *host, unsigned *addr_be)
{
    SDL_AtomicLock(&s_dns_lock);
    for (int i = 0; i < s_cache_n; i++)
        if (!strcmp(s_cache_host[i], host)) { *addr_be = s_cache_addr[i]; SDL_AtomicUnlock(&s_dns_lock); return true; }
    SDL_AtomicUnlock(&s_dns_lock);

    struct in_addr a;
    if (inet_aton(host, &a)) { *addr_be = a.s_addr; return true; }
    if (dns_lookup(host, addr_be)) {
        SDL_AtomicLock(&s_dns_lock);
        bool seen = false;
        for (int i = 0; i < s_cache_n; i++) if (!strcmp(s_cache_host[i], host)) { seen = true; break; }
        if (!seen && s_cache_n < 8) {
            snprintf(s_cache_host[s_cache_n], 128, "%s", host);
            s_cache_addr[s_cache_n] = *addr_be;
            s_cache_n++;
        }
        SDL_AtomicUnlock(&s_dns_lock);
        return true;
    }

    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    if (getaddrinfo(host, NULL, &hints, &res) == 0 && res) {
        *addr_be = ((struct sockaddr_in *)res->ai_addr)->sin_addr.s_addr;
        freeaddrinfo(res);
        return true;
    }

    OrbisNetId rid;
    if (s_pool >= 0 && (rid = sceNetResolverCreate("resolver", s_pool, 0)) > 0) {
        OrbisNetInAddr ina;
        int rc = sceNetResolverStartNtoa(rid, host, &ina, 5, 3, 0);
        sceNetResolverDestroy(rid);
        if (rc == 0) { *addr_be = ina.s_addr; return true; }
        log_printf("resolver %s -> %d (0x%x)", host, rc, (unsigned)rc);
    }
    return false;
}

/* connect с настоящим таймаутом: блокирующий connect на PS4 ждёт ~75 с */
void net_nosigpipe(int fd)
{
    int one = 1;
    setsockopt(fd, SOL_SOCKET, 0x0800 /* SO_NOSIGPIPE (FreeBSD) */, &one, sizeof one);
}

int net_connect_sa(const struct sockaddr_in *sa, int timeout_ms)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    net_nosigpipe(fd);
    /* fcntl(O_NONBLOCK) на сокетах PS4 не действует — у ядра Sony своя опция SO_NBIO */
    int on = 1, off = 0;
    setsockopt(fd, SOL_SOCKET, 0x1200 /* SO_NBIO */, &on, sizeof on);
    int rc = connect(fd, (const struct sockaddr *)sa, sizeof *sa);
    if (rc != 0 && errno != EINPROGRESS) { int e = errno; close(fd); errno = e; return -1; }
    if (rc != 0) {
        /* select на PS4 бывает «готов» раньше, чем соединение установлено: подтверждаем getpeername */
        uint32_t deadline = SDL_GetTicks() + (uint32_t)timeout_ms;
        for (;;) {
            fd_set w;
            FD_ZERO(&w);
            FD_SET(fd, &w);
            int left = (int)(deadline - SDL_GetTicks());
            if (left <= 0) { close(fd); errno = ETIMEDOUT; return -1; }
            struct timeval tv = { left / 1000, (left % 1000) * 1000 };
            if (select(fd + 1, NULL, &w, NULL, &tv) <= 0) { close(fd); errno = ETIMEDOUT; return -1; }
            int err = 0;
            socklen_t el = sizeof err;
            getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el);
            if (err && err != EINPROGRESS && err != EALREADY) { close(fd); errno = err; return -1; }
            struct sockaddr_in peer;
            socklen_t pl = sizeof peer;
            if (getpeername(fd, (struct sockaddr *)&peer, &pl) == 0) break;   /* соединение есть */
            SDL_Delay(30);
        }
    }
    setsockopt(fd, SOL_SOCKET, 0x1200 /* SO_NBIO */, &off, sizeof off);
    return fd;
}

int net_connect(const char *host, int port, int timeout_ms)
{
    unsigned addr;
    if (!net_resolve(host, &addr)) return -1;

    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)port);
    sa.sin_addr.s_addr = addr;

    int fd = net_connect_sa(&sa, timeout_ms);
    if (fd < 0) {
        log_printf("connect %s:%d failed: %d", host, port, errno);
        return -1;
    }

    struct timeval tv = { timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    return fd;
}

/* Хосты своей /24 с открытым TCP-портом. Пачками по 64 неблокирующих connect, ~0.8 с на пачку;
   «соединилось» проверяем getpeername — select на PS4 бывает «готов» раньше времени. */
int net_scan_port(int port, char out[][16], int max)
{
    OrbisNetCtlInfo info;
    memset(&info, 0, sizeof info);
    if (sceNetCtlGetInfo(ORBIS_NET_CTL_INFO_IP_ADDRESS, &info) != 0) return -1;
    struct in_addr me;
    if (!inet_aton(info.ip_address, &me)) return -1;
    uint32_t base = ntohl(me.s_addr) & 0xFFFFFF00u;   /* shortcut: только /24, даже если маска шире — иначе сотни секунд */
    int found = 0;
    for (int from = 1; from < 255 && found < max; from += 64) {
        int fd[64], host[64], n = 0;
        for (int h = from; h < from + 64 && h < 255; h++) {
            if ((base | (uint32_t)h) == ntohl(me.s_addr)) continue;
            int s = socket(AF_INET, SOCK_STREAM, 0);
            if (s < 0) break;
            net_nosigpipe(s);
            int on = 1;
            setsockopt(s, SOL_SOCKET, 0x1200 /* SO_NBIO */, &on, sizeof on);
            struct sockaddr_in sa;
            memset(&sa, 0, sizeof sa);
            sa.sin_family = AF_INET;
            sa.sin_port = htons((uint16_t)port);
            sa.sin_addr.s_addr = htonl(base | (uint32_t)h);
            if (connect(s, (struct sockaddr *)&sa, sizeof sa) != 0 && errno != EINPROGRESS) { close(s); continue; }
            fd[n] = s; host[n++] = h;
        }
        for (int t = 0; t < 16; t++) {   /* 16 × 50 мс */
            SDL_Delay(50);
            for (int i = 0; i < n; i++) {
                struct sockaddr_in peer;
                socklen_t pl = sizeof peer;
                if (fd[i] < 0 || getpeername(fd[i], (struct sockaddr *)&peer, &pl) != 0) continue;
                if (found < max) snprintf(out[found++], 16, "%u.%u.%u.%u", base >> 24, (base >> 16) & 255, (base >> 8) & 255, (unsigned)host[i]);
                close(fd[i]); fd[i] = -1;
            }
        }
        for (int i = 0; i < n; i++) if (fd[i] >= 0) close(fd[i]);
    }
    return found;
}

void net_why(const char *url, char *out, size_t n)
{
    Url u;
    if (url_parse(url, &u) != 0) { snprintf(out, n, "Неверная ссылка"); return; }
    OrbisNetCtlInfo info;
    memset(&info, 0, sizeof info);
    struct in_addr me;
    if (sceNetCtlGetInfo(ORBIS_NET_CTL_INFO_IP_ADDRESS, &info) != 0 || !inet_aton(info.ip_address, &me) || !me.s_addr) {
        snprintf(out, n, "Консоль не подключена к сети — проверьте Настройки → Сеть");
        return;
    }
    unsigned a;
    if (!net_resolve(u.host, &a)) {
        snprintf(out, n, "Не находится адрес %s — проверьте интернет; DNS в настройках сети консоли лучше поставить «Автоматически»", u.host);
        return;
    }
    int fd = net_connect(u.host, u.port, 5000);
    if (fd < 0) {
        snprintf(out, n, "%s не отвечает. Откройте сайт с телефона в той же сети: если и там не открывается — сайт недоступен или его блокирует провайдер", u.host);
        return;
    }
    close(fd);
    snprintf(out, n, "%s на связи, но страницу не отдал — попробуйте позже (△ — повторить)", u.host);
}
