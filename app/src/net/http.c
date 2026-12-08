#define _GNU_SOURCE
#include <stdio.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <orbis/Http.h>
#include <orbis/Ssl.h>
#include <orbis/Sysmodule.h>

#include "net/http.h"
#include "net/net.h"
#include "net/tls.h"
#include "net/url.h"
#include <sys/socket.h>
#include <sys/time.h>
#include "sys/log.h"

#define POOL_HTTP (256 * 1024)

static int32_t s_http_ctx = -1;
static int32_t s_ssl_ctx = -1;

int http_global_init(int memid)
{
    if (s_http_ctx >= 0) return 0;

    sceSysmoduleLoadModule(ORBIS_SYSMODULE_INTERNAL_SSL);
    sceSysmoduleLoadModule(ORBIS_SYSMODULE_INTERNAL_HTTP);

    s_ssl_ctx = sceSslInit(128 * 1024);
    log_printf("sceSslInit=%d", s_ssl_ctx);
    if (s_ssl_ctx < 0) return -1;

    s_http_ctx = sceHttpInit(memid, s_ssl_ctx, POOL_HTTP);
    log_printf("sceHttpInit=%d", s_http_ctx);
    return s_http_ctx < 0 ? -1 : 0;
}

/* post != NULL — POST с телом application/x-www-form-urlencoded (поиск на сайте). */
static int32_t sce_req(const char *url, const char *post, HttpSink sink, void *ud, char **body, size_t *body_len, size_t max_body)
{
    if (http_global_init(-1) != 0) return -1;

    int32_t tmpl = sceHttpCreateTemplate(s_http_ctx, HTTP_UA, ORBIS_HTTP_VERSION_1_1, 0);
    if (tmpl < 0) { log_printf("CreateTemplate=%d", tmpl); return -2; }

    ((int32_t(*)(int32_t,int32_t))sceHttpSetAutoRedirect)(tmpl, 1);
    sceHttpAddRequestHeader(tmpl, "Accept-Encoding", "identity", 1);

    int32_t conn = sceHttpCreateConnectionWithURL(tmpl, url, false);
    if (conn < 0) { log_printf("CreateConn=%d", conn); sceHttpDeleteTemplate(tmpl); return -3; }

    size_t post_len = post ? strlen(post) : 0;
    if (post) sceHttpAddRequestHeader(tmpl, "Content-Type", "application/x-www-form-urlencoded", 1);
    int32_t req = sceHttpCreateRequestWithURL(conn, post ? ORBIS_METHOD_POST : ORBIS_METHOD_GET, url, post_len);
    if (req < 0) {
        log_printf("CreateReq=%d", req);
        sceHttpDeleteConnection(conn);
        sceHttpDeleteTemplate(tmpl);
        return -4;
    }

    int32_t rc = sceHttpSendRequest(req, post, post_len);
    if (rc < 0) {
        log_printf("SendRequest=0x%08x", (unsigned)rc);
        sceHttpDeleteRequest(req);
        sceHttpDeleteConnection(conn);
        sceHttpDeleteTemplate(tmpl);
        return -5;
    }

    int status = 0;
    sceHttpGetStatusCode(req, &status);

    char *buf = NULL;
    size_t cap = 0, len = 0;
    if (body && max_body) {
        cap = 65536;
        buf = malloc(cap);
        if (!buf) { sceHttpAbortRequest(req); goto done; }
    }

    char tmp[16384];
    int r;
    while ((r = sceHttpReadData(req, tmp, sizeof tmp)) > 0) {
        if (sink) sink(ud, tmp, (size_t)r);
        else if (buf) {
            if (len + (size_t)r >= cap) {
                size_t nc = cap * 2;
                if (nc > max_body + 1) nc = max_body + 1;
                if (nc <= cap) break;
                char *nb = realloc(buf, nc);
                if (!nb) break;
                buf = nb;
                cap = nc;
            }
            memcpy(buf + len, tmp, (size_t)r);
        }
        len += (size_t)r;
    }

done:
    sceHttpDeleteRequest(req);
    sceHttpDeleteConnection(conn);
    sceHttpDeleteTemplate(tmpl);

    if (buf) { buf[len < cap ? len : cap - 1] = 0; *body = buf; }
    if (body_len) *body_len = len;
    return status ? status : -6;
}

/* Свой клиент на mbedTLS + cacert.pem. Системный SSL прошивки 9.00 не знает новой цепочки
   Let's Encrypt (YE2 → Root YE → X2 ← X1): love-games1 с ней — SendRequest 0x809517d5.
   HTTP/1.0 — чтобы сервер не слал chunked. */
static int32_t mb_req(const char *url, const char *post, HttpSink sink, void *ud, char **body, size_t *body_len, size_t max_body, int depth)
{
    Url u;
    if (url_parse(url, &u) != 0) return -1;
    int fd = net_connect(u.host, u.port, 10000);
    if (fd < 0) return -3;
    struct timeval tv = { 20, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    TlsConn *tls = NULL;
    if (!strcmp(u.scheme, "https") && !(tls = tls_open(fd, u.host))) { close(fd); return -5; }

    size_t post_len = post ? strlen(post) : 0;
    char hdr[2048];
    int hl = snprintf(hdr, sizeof hdr, "%s %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: %s\r\nAccept-Encoding: identity\r\n",
                      post ? "POST" : "GET", u.path, u.host, HTTP_UA);
    int st = -5;
    if (hl < 0 || hl >= (int)sizeof hdr) goto out;
    if (post) {
        int w = snprintf(hdr + hl, sizeof hdr - (size_t)hl, "Content-Type: application/x-www-form-urlencoded\r\nContent-Length: %u\r\n", (unsigned)post_len);
        if (w < 0 || w >= (int)sizeof hdr - hl) goto out;
        hl += w;
    }
    {
        int w = snprintf(hdr + hl, sizeof hdr - (size_t)hl, "\r\n");
        if (w < 0 || w >= (int)sizeof hdr - hl) goto out;
        hl += w;
    }
    #define MB_W(p, n) (tls ? tls_write(tls, p, n) : (int)send(fd, p, n, 0))
    #define MB_R(p, n) (tls ? tls_read(tls, p, n) : (int)recv(fd, p, n, 0))
    if (MB_W(hdr, (size_t)hl) < 0 || (post_len && MB_W(post, post_len) < 0)) goto out;

    /* заголовки ответа */
    char head[16384];
    size_t hn = 0;
    char *eoh = NULL;
    while (!eoh && hn + 1 < sizeof head) {
        int r = MB_R(head + hn, sizeof head - 1 - hn);
        if (r <= 0) goto out;
        hn += (size_t)r;
        head[hn] = 0;
        eoh = strstr(head, "\r\n\r\n");
    }
    if (!eoh) goto out;
    *eoh = 0;
    st = 0;
    sscanf(head, "HTTP/%*s %d", &st);
    if (st >= 301 && st <= 308 && depth < 5) {
        char *loc = strcasestr(head, "\r\nLocation:");
        if (loc) {
            loc += 11;
            while (*loc == ' ') loc++;
            char *e = strstr(loc, "\r\n");
            if (e) *e = 0;
            char next[1400];
            url_join(url, loc, next, sizeof next);
            if (tls) tls_close(tls);
            close(fd);
            return mb_req(next, st >= 307 ? post : NULL, sink, ud, body, body_len, max_body, depth + 1);
        }
    }

    /* тело: остаток после заголовков и дальше до закрытия */
    char *buf = NULL;
    size_t cap = 0, len = 0;
    if (body && max_body) { cap = 65536; buf = malloc(cap); }
    char tmp[16384];
    char *chunk = eoh + 4;
    int r = (int)(hn - (size_t)(chunk - head));
    for (;;) {
        if (r > 0) {
            if (sink) sink(ud, chunk, (size_t)r);
            else if (buf) {
                if (len + (size_t)r >= cap) {
                    size_t nc = cap * 2;
                    while (nc < len + (size_t)r + 1) nc *= 2;
                    if (nc > max_body + 1) nc = max_body + 1;
                    char *nb = nc > cap ? realloc(buf, nc) : NULL;
                    if (!nb) break;
                    buf = nb;
                    cap = nc;
                    if (len + (size_t)r >= cap) r = (int)(cap - 1 - len);
                }
                memcpy(buf + len, chunk, (size_t)r);
            }
            len += (size_t)r;
        }
        r = MB_R(tmp, sizeof tmp);
        if (r <= 0) break;
        chunk = tmp;
    }
    if (buf) { buf[len < cap ? len : cap - 1] = 0; *body = buf; }
    if (body_len) *body_len = len;
out:
    #undef MB_W
    #undef MB_R
    if (tls) tls_close(tls);
    close(fd);
    return st ? st : -6;
}

/* Сначала системный HTTP; если его SSL не принял сертификат сайта — дальше сразу свой TLS. */
static int32_t do_req(const char *url, const char *post, HttpSink sink, void *ud, char **body, size_t *body_len, size_t max_body)
{
    static volatile bool s_own_tls;
    bool https = !strncmp(url, "https://", 8);
    if (!(https && s_own_tls)) {
        int32_t st = sce_req(url, post, sink, ud, body, body_len, max_body);
        if (st != -5 || !https) return st;
        s_own_tls = true;   /* shortcut: один флаг на все сайты — сейчас HTTPS только love-games1 */
        log_printf("http: системный SSL отказал, дальше свой TLS");
    }
    return mb_req(url, post, sink, ud, body, body_len, max_body, 0);
}

int http_get_mem(const char *url, char **out, size_t *out_len, size_t max_body)
{
    *out = NULL;
    if (out_len) *out_len = 0;
    int st = do_req(url, NULL, NULL, NULL, out, out_len, max_body);
    log_printf("GET %s -> %d (%u)", url, st, (unsigned)(out_len ? *out_len : 0));
    return st;
}

int http_post_mem(const char *url, const char *form, char **out, size_t *out_len, size_t max_body)
{
    *out = NULL;
    if (out_len) *out_len = 0;
    int st = do_req(url, form, NULL, NULL, out, out_len, max_body);
    log_printf("POST %s -> %d (%u)", url, st, (unsigned)(out_len ? *out_len : 0));
    return st;
}

int http_get_stream(const char *url, HttpSink sink, void *ud, size_t *got)
{
    return do_req(url, NULL, sink, ud, NULL, got, 0);
}

