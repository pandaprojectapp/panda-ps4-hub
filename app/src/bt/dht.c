#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <SDL.h>

#include "bt/dht.h"
#include "bt/bencode.h"
#include "net/net.h"
#include "sys/log.h"

int peers_add(char peers[][6], int n, int max, const char *p6)
{
    if (n >= max || !memcmp(p6, "\0\0\0\0", 4) || (p6[4] == 0 && p6[5] == 0)) return n;
    for (int k = 0; k < n; k++) if (!memcmp(peers[k], p6, 6)) return n;
    memcpy(peers[n], p6, 6);
    return n + 1;
}

static int udp_socket(int timeout_ms)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return -1;
    struct timeval tv = { timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    return fd;
}

static bool host_port(const char *url, const char *scheme, char *host, int hsz, int *port)
{
    size_t sl = strlen(scheme);
    if (strncmp(url, scheme, sl)) return false;
    const char *h = url + sl, *colon = strchr(h, ':');
    if (!colon || colon - h >= hsz) return false;
    memcpy(host, h, (size_t)(colon - h));
    host[colon - h] = 0;
    *port = atoi(colon + 1);
    return *port > 0;
}

static void put64(unsigned char *p, uint64_t v) { for (int i = 7; i >= 0; i--) { p[i] = (unsigned char)v; v >>= 8; } }
static void put32(unsigned char *p, uint32_t v) { for (int i = 3; i >= 0; i--) { p[i] = (unsigned char)v; v >>= 8; } }
static uint32_t get32(const unsigned char *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

int udp_announce(const char *url, const unsigned char ih[20], const char *peer_id,
                 uint64_t left, char peers[][6], int n, int max)
{
    char host[256];
    int port;
    unsigned addr;
    if (!host_port(url, "udp://", host, sizeof host, &port) || !net_resolve(host, &addr)) {
        log_printf("udp tracker %s: адрес не найден", url);
        return n;
    }
    int fd = udp_socket(4000);
    if (fd < 0) return n;
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)port);
    sa.sin_addr.s_addr = addr;

    unsigned char req[98], resp[2048];
    uint32_t tid = (uint32_t)rand();
    put64(req, 0x41727101980ull);
    put32(req + 8, 0);
    put32(req + 12, tid);
    int r = -1;
    for (int tries = 0; tries < 2 && r < 16; tries++) {
        sendto(fd, req, 16, 0, (struct sockaddr *)&sa, sizeof sa);
        r = (int)recv(fd, resp, sizeof resp, 0);
    }
    if (r < 16 || get32(resp) != 0 || get32(resp + 4) != tid) { close(fd); log_printf("udp tracker %s: нет ответа", url); return n; }

    memcpy(req, resp + 8, 8);              /* connection_id */
    put32(req + 8, 1);                     /* announce */
    put32(req + 12, ++tid);
    memcpy(req + 16, ih, 20);
    memcpy(req + 36, peer_id, 20);
    put64(req + 56, 0);
    put64(req + 64, left);
    put64(req + 72, 0);
    put32(req + 80, 2);                    /* event=started */
    put32(req + 84, 0);
    put32(req + 88, (uint32_t)rand());
    put32(req + 92, 0xFFFFFFFFu);          /* num_want = -1 */
    req[96] = 6881 >> 8; req[97] = 6881 & 0xff;
    sendto(fd, req, sizeof req, 0, (struct sockaddr *)&sa, sizeof sa);
    r = (int)recv(fd, resp, sizeof resp, 0);
    close(fd);
    int before = n;
    if (r >= 20 && get32(resp) == 1 && get32(resp + 4) == tid)
        for (int i = 20; i + 6 <= r; i += 6) n = peers_add(peers, n, max, (const char *)resp + i);
    log_printf("udp tracker %s -> +%d пиров", url, n - before);
    return n;
}

/* ---------- DHT ---------- */

typedef struct { unsigned char id[20]; unsigned char dist[20]; char addr[6]; bool asked; char token[32]; int toklen; } Node;

static void xor_dist(const unsigned char *a, const unsigned char *b, unsigned char *out)
{
    for (int i = 0; i < 20; i++) out[i] = a[i] ^ b[i];
}

static int node_cmp(const void *x, const void *y)
{
    return memcmp(((const Node *)x)->dist, ((const Node *)y)->dist, 20);
}

static int add_node(Node *nodes, int nn, int max, const unsigned char *id, const unsigned char *ih, const char *addr)
{
    if (!memcmp(addr, "\0\0\0\0", 4)) return nn;
    for (int i = 0; i < nn; i++) if (!memcmp(nodes[i].addr, addr, 6)) return nn;
    if (nn >= max) return nn;
    memcpy(nodes[nn].id, id, 20);
    xor_dist(id, ih, nodes[nn].dist);
    memcpy(nodes[nn].addr, addr, 6);
    nodes[nn].asked = false;
    nodes[nn].toklen = 0;
    return nn + 1;
}

static void send_get_peers(int fd, const Node *nd, const unsigned char *my_id, const unsigned char *ih)
{
    char msg[160];
    int len = 0;
    len += sprintf(msg + len, "d1:ad2:id20:");
    memcpy(msg + len, my_id, 20); len += 20;
    len += sprintf(msg + len, "9:info_hash20:");
    memcpy(msg + len, ih, 20); len += 20;
    len += sprintf(msg + len, "e1:q9:get_peers1:t2:gp1:y1:qe");
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    memcpy(&sa.sin_addr.s_addr, nd->addr, 4);
    memcpy(&sa.sin_port, nd->addr + 4, 2);
    sendto(fd, msg, (size_t)len, 0, (struct sockaddr *)&sa, sizeof sa);
}

int dht_get_peers(const unsigned char ih[20], char peers[][6], int n, int max,
                  int budget_ms, volatile bool *stop)
{
    enum { MAXN = 512 };
    Node *nodes = calloc(MAXN, sizeof *nodes);
    if (!nodes) return n;
    int nn = 0;
    unsigned char my_id[20];
    for (int i = 0; i < 20; i++) my_id[i] = (unsigned char)rand();

    static const struct { const char *h; int port; } boot[] = {
        { "router.bittorrent.com", 6881 }, { "dht.transmissionbt.com", 6881 },
        { "router.utorrent.com", 6881 }, { "dht.libtorrent.org", 25401 },
    };
    for (size_t i = 0; i < sizeof boot / sizeof boot[0]; i++) {
        unsigned a;
        if (!net_resolve(boot[i].h, &a)) continue;
        char addr[6];
        uint16_t p = htons((uint16_t)boot[i].port);
        memcpy(addr, &a, 4); memcpy(addr + 4, &p, 2);
        unsigned char fake[20];
        memcpy(fake, ih, 20); fake[19] ^= (unsigned char)(0x80 + i);   /* условно «далёкие» узлы */
        fake[0] ^= 0xff;
        nn = add_node(nodes, nn, MAXN, fake, ih, addr);
    }
    int fd = udp_socket(300);
    if (fd < 0 || !nn) { free(nodes); if (fd >= 0) close(fd); log_printf("dht: нет bootstrap-узлов"); return n; }

    int before = n, responses = 0, queries = 0, packets = 0, bad = 0, idle_rounds = 0;
    unsigned start = SDL_GetTicks();
    while (SDL_GetTicks() - start < (unsigned)budget_ms && !(stop && *stop) && n < max) {
        qsort(nodes, (size_t)nn, sizeof *nodes, node_cmp);
        if (nn > MAXN / 2) nn = MAXN / 2;   /* держим ближайшие к цели — так поиск сходится */
        int sent = 0;
        for (int i = 0; i < nn && sent < 16; i++)
            if (!nodes[i].asked) { send_get_peers(fd, &nodes[i], my_id, ih); nodes[i].asked = true; sent++; }
        queries += sent;

        /* ответы приходят и через секунды — ждём их, даже если спрашивать пока некого */
        unsigned wait_until = SDL_GetTicks() + 1200;
        while (SDL_GetTicks() < wait_until) {
            char buf[2048];
            struct sockaddr_in from;
            socklen_t fl = sizeof from;
            int r = (int)recvfrom(fd, buf, sizeof buf, 0, (struct sockaddr *)&from, &fl);
            if (r <= 0) continue;
            packets++;
            BenNode *root = ben_parse(buf, (size_t)r);
            if (!root) { bad++; continue; }
            BenNode *rr = ben_dict_get(root, "r");
            if (rr) {
                responses++;
                BenNode *tok = ben_dict_get(rr, "token");
                if (tok && tok->type == BEN_STR && tok->len <= 32)   /* токен нужен для announce_peer */
                    for (int i = 0; i < nn; i++)
                        if (!memcmp(nodes[i].addr, &from.sin_addr.s_addr, 4) && !memcmp(nodes[i].addr + 4, &from.sin_port, 2)) {
                            memcpy(nodes[i].token, tok->str, tok->len);
                            nodes[i].toklen = (int)tok->len;
                        }
                BenNode *vals = ben_dict_get(rr, "values");
                if (vals && vals->type == BEN_LIST)
                    for (BenNode *v = vals->child; v; v = v->next)
                        if (v->type == BEN_STR && v->len == 6) n = peers_add(peers, n, max, v->str);
                BenNode *nds = ben_dict_get(rr, "nodes");
                if (nds && nds->type == BEN_STR)
                    for (size_t i = 0; i + 26 <= nds->len; i += 26)
                        nn = add_node(nodes, nn, MAXN, (const unsigned char *)nds->str + i, ih, nds->str + i + 20);
            }
            ben_free(root);
        }
        if (n - before >= 40) break;   /* пиров хватит */
        if (!sent && ++idle_rounds >= 4) {   /* узлы кончились — заново через bootstrap */
            for (int i = 0; i < nn; i++) nodes[i].asked = false;
            idle_rounds = 0;
        }
    }
    /* сообщаем ближайшим узлам, что мы тоже раздаём этот торрент: так нас найдут пиры за NAT */
    qsort(nodes, (size_t)nn, sizeof *nodes, node_cmp);
    int announced = 0;
    for (int i = 0; i < nn && announced < 8; i++) {
        if (!nodes[i].toklen) continue;
        char msg[200];
        int len = sprintf(msg, "d1:ad2:id20:");
        memcpy(msg + len, my_id, 20); len += 20;
        len += sprintf(msg + len, "9:info_hash20:");
        memcpy(msg + len, ih, 20); len += 20;
        len += sprintf(msg + len, "4:porti6881e5:token%d:", nodes[i].toklen);
        memcpy(msg + len, nodes[i].token, (size_t)nodes[i].toklen); len += nodes[i].toklen;
        len += sprintf(msg + len, "e1:q13:announce_peer1:t2:ap1:y1:qe");
        struct sockaddr_in sa;
        memset(&sa, 0, sizeof sa);
        sa.sin_family = AF_INET;
        memcpy(&sa.sin_addr.s_addr, nodes[i].addr, 4);
        memcpy(&sa.sin_port, nodes[i].addr + 4, 2);
        sendto(fd, msg, (size_t)len, 0, (struct sockaddr *)&sa, sizeof sa);
        announced++;
    }
    close(fd);
    free(nodes);
    log_printf("dht: анонс себя на %d узлах", announced);
    log_printf("dht: запросов %d, пакетов %d, битых %d, ответов %d, узлов %d, +%d пиров",
               queries, packets, bad, responses, nn, n - before);
    return n;
}
