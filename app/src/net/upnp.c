#define _GNU_SOURCE   /* strcasestr */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#include "net/upnp.h"
#include "net/net.h"
#include "sys/log.h"

/* LOCATION из ответа SSDP: http://192.168.1.1:5000/rootDesc.xml */
static bool ssdp_location(char *loc, size_t sz)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return false;
    struct timeval tv = { 3, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons(1900);
    sa.sin_addr.s_addr = inet_addr("239.255.255.250");
    static const char *const st[] = {
        "urn:schemas-upnp-org:device:InternetGatewayDevice:1",
        "urn:schemas-upnp-org:service:WANIPConnection:1",
    };
    for (int k = 0; k < 2; k++) {
        char req[300];
        int n = snprintf(req, sizeof req, "M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\n"
                         "MAN: \"ssdp:discover\"\r\nMX: 2\r\nST: %s\r\n\r\n", st[k]);
        sendto(fd, req, (size_t)n, 0, (struct sockaddr *)&sa, sizeof sa);
    }
    char buf[1500];
    bool ok = false;
    for (int i = 0; i < 4 && !ok; i++) {
        int r = (int)recv(fd, buf, sizeof buf - 1, 0);
        if (r <= 0) break;
        buf[r] = 0;
        char *l = strcasestr(buf, "\nLOCATION:");
        if (!l) continue;
        l += 10;
        while (*l == ' ') l++;
        size_t len = strcspn(l, "\r\n");
        if (len >= sz) continue;
        memcpy(loc, l, len);
        loc[len] = 0;
        ok = true;
    }
    close(fd);
    return ok;
}

/* Простой HTTP по сырому сокету; ответ в malloc-буфере. local_ip — наш адрес в этой сети. */
static char *http_raw(const char *host, int port, const char *req, char *local_ip, size_t ipsz)
{
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)port);
    sa.sin_addr.s_addr = inet_addr(host);
    int fd = net_connect_sa(&sa, 3000);
    if (fd < 0) return NULL;
    struct timeval tv = { 4, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    if (local_ip) {
        struct sockaddr_in me;
        socklen_t ml = sizeof me;
        getsockname(fd, (struct sockaddr *)&me, &ml);
        snprintf(local_ip, ipsz, "%s", inet_ntoa(me.sin_addr));
    }
    send(fd, req, strlen(req), 0);
    size_t cap = 65536, len = 0;
    char *buf = malloc(cap);
    if (!buf) { close(fd); return NULL; }
    for (;;) {
        int r = (int)recv(fd, buf + len, cap - len - 1, 0);
        if (r <= 0) break;
        len += (size_t)r;
        if (len + 1 >= cap) break;
    }
    close(fd);
    buf[len] = 0;
    return buf;
}

static bool split_url(const char *url, char *host, size_t hsz, int *port, const char **path)
{
    if (strncmp(url, "http://", 7)) return false;
    const char *h = url + 7, *slash = strchr(h, '/'), *colon = strchr(h, ':');
    if (!slash) slash = h + strlen(h);
    if (colon && colon < slash) { *port = atoi(colon + 1); } else { colon = slash; *port = 80; }
    if ((size_t)(colon - h) >= hsz) return false;
    memcpy(host, h, (size_t)(colon - h));
    host[colon - h] = 0;
    *path = *slash ? slash : "/";
    return true;
}

bool upnp_map_tcp(int port, const char *desc)
{
    char loc[512], host[64];
    int hport;
    const char *path;
    if (!ssdp_location(loc, sizeof loc)) { log_printf("upnp: роутер не ответил на SSDP"); return false; }
    if (!split_url(loc, host, sizeof host, &hport, &path)) return false;

    char req[1024];
    snprintf(req, sizeof req, "GET %s HTTP/1.1\r\nHost: %s:%d\r\nConnection: close\r\n\r\n", path, host, hport);
    char me[32] = "";
    char *xml = http_raw(host, hport, req, me, sizeof me);
    if (!xml) { log_printf("upnp: описание %s не скачалось", loc); return false; }

    const char *svc = NULL, *svc_type = NULL;
    static const char *const types[] = {
        "urn:schemas-upnp-org:service:WANIPConnection:1",
        "urn:schemas-upnp-org:service:WANIPConnection:2",
        "urn:schemas-upnp-org:service:WANPPPConnection:1",
    };
    for (int i = 0; i < 3 && !svc; i++) { svc = strstr(xml, types[i]); svc_type = types[i]; }
    const char *cu = svc ? strstr(svc, "<controlURL>") : NULL;
    if (!cu) { log_printf("upnp: в описании нет WAN-сервиса"); free(xml); return false; }
    cu += 12;
    char ctrl[256];
    size_t cl = strcspn(cu, "<");
    if (cl >= sizeof ctrl) cl = sizeof ctrl - 1;
    memcpy(ctrl, cu, cl);
    ctrl[cl] = 0;
    free(xml);

    const char *cpath = ctrl;
    if (!strncmp(ctrl, "http://", 7)) {
        char h2[64];
        if (split_url(ctrl, h2, sizeof h2, &hport, &cpath)) snprintf(host, sizeof host, "%s", h2);
    }

    int code = 0;
    for (int pi = 0; pi < 2; pi++) {   /* TCP — обычные пиры, UDP — uTP на том же порту */
        const char *proto = pi ? "UDP" : "TCP";
        char body[1200];
        int bl = snprintf(body, sizeof body,
            "<?xml version=\"1.0\"?>\r\n<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
            "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body>"
            "<u:AddPortMapping xmlns:u=\"%s\"><NewRemoteHost></NewRemoteHost>"
            "<NewExternalPort>%d</NewExternalPort><NewProtocol>%s</NewProtocol>"
            "<NewInternalPort>%d</NewInternalPort><NewInternalClient>%s</NewInternalClient>"
            "<NewEnabled>1</NewEnabled><NewPortMappingDescription>%s</NewPortMappingDescription>"
            "<NewLeaseDuration>0</NewLeaseDuration></u:AddPortMapping></s:Body></s:Envelope>\r\n",
            svc_type, port, proto, port, me, desc);
        char soap[2048];
        snprintf(soap, sizeof soap,
            "POST %s HTTP/1.1\r\nHost: %s:%d\r\nContent-Type: text/xml; charset=\"utf-8\"\r\n"
            "SOAPAction: \"%s#AddPortMapping\"\r\nContent-Length: %d\r\nConnection: close\r\n\r\n%s",
            cpath, host, hport, svc_type, bl, body);
        char *resp = http_raw(host, hport, soap, NULL, 0);
        int c = 0;
        if (resp) sscanf(resp, "HTTP/%*s %d", &c);
        log_printf("upnp: %s -> %s:%d %s, HTTP %d", host, me, port, proto, c);
        free(resp);
        if (!pi) code = c;
    }
    return code == 200;
}
