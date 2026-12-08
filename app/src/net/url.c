#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "net/url.h"

int url_parse(const char *url, Url *u)
{
    memset(u, 0, sizeof *u);
    const char *p = strstr(url, "://");
    if (!p) return -1;
    size_t sl = (size_t)(p - url);
    if (sl >= sizeof u->scheme) return -1;
    memcpy(u->scheme, url, sl);
    p += 3;

    const char *slash = strchr(p, '/');
    const char *end = slash ? slash : p + strlen(p);
    const char *colon = memchr(p, ':', (size_t)(end - p));
    const char *host_end = colon ? colon : end;
    if (host_end == p) return -1;
    size_t hl = (size_t)(host_end - p);
    if (hl >= sizeof u->host) return -1;
    memcpy(u->host, p, hl);

    u->port = !strcmp(u->scheme, "https") ? 443 : 80;
    if (colon) u->port = atoi(colon + 1);

    if (slash) snprintf(u->path, sizeof u->path, "%s", slash);
    else snprintf(u->path, sizeof u->path, "/");
    return 0;
}

void url_join(const char *base, const char *rel, char *out, int out_sz)
{
    if (!rel) { snprintf(out, out_sz, "%s", base); return; }
    if (strstr(rel, "://")) { snprintf(out, out_sz, "%s", rel); return; }
    if (rel[0] == '/') {
        Url b;
        if (url_parse(base, &b) == 0) {
            int def_port = !strcmp(b.scheme, "https") ? 443 : 80;
            if (b.port != def_port)
                snprintf(out, (size_t)out_sz, "%s://%s:%d%s", b.scheme, b.host, b.port, rel);
            else
                snprintf(out, (size_t)out_sz, "%s://%s%s", b.scheme, b.host, rel);
        }
        else snprintf(out, out_sz, "%s", rel);
        return;
    }
    /* относительно каталога */
    snprintf(out, out_sz, "%s", base);
    char *q = strrchr(out, '/');
    if (q) snprintf(q + 1, out_sz - (int)(q + 1 - out), "%s", rel);
}
