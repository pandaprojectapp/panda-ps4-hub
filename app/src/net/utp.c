/* uTP (BEP 29): BitTorrent поверх UDP — минимальный, но честный.
 * Приём: окно переупорядочивания RWIN пакетов, selective ACK, окно по заполненности буфера.
 * Отправка: у нас это только рукопожатие и запросы блоков — повтор по таймауту без LEDBAT
 *   (shortcut: свой поток мы почти не шлём; если начнём раздавать — нужен LEDBAT).
 * Каждое соединение — пара TCP-сокетов на 127.0.0.1: движок пишет в один конец,
 * код пира читает другой как обычный сокет. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/select.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <SDL.h>

#include "net/utp.h"
#include "net/net.h"
#include "sys/log.h"
#include "sys/job.h"

enum { ST_DATA, ST_FIN, ST_STATE, ST_RESET, ST_SYN };
enum { CS_SYN_SENT, CS_CONNECTED, CS_DEAD };

#define HDR      20
#define MAXPAY   1380          /* полезная нагрузка исходящего пакета — влезает в любой MTU */
#define RWIN     4096          /* пакетов в окне переупорядочивания (~5.6 МБ) */
#define OUTQ     128           /* неподтверждённых исходящих пакетов */
#define MAXC     64            /* одновременных uTP-соединений */
#define RECV_CAP (4u << 20)    /* сколько держим непрочитанного пиром, дальше окно закрывается */
#define SO_NBIO_ 0x1200        /* неблокирующий сокет на PS4 (fcntl там не работает) */

typedef struct { uint16_t seq; uint8_t type; int len; uint32_t sent_ms; int tries; uint8_t *pay; } Out;

typedef struct {
    int st;
    struct sockaddr_in sa;
    uint16_t rid, sid;          /* id, с которым пакеты приходят к нам / уходят от нас */
    uint16_t seq, ack;          /* следующий наш seq; последний принятый по порядку */
    int efd;                    /* конец пары у движка */
    Out out[OUTQ]; int nout;
    uint8_t *rq[RWIN]; uint16_t rql[RWIN]; uint8_t rqh[RWIN];
    uint8_t *pend; size_t pl, po, pcap;   /* принятое по порядку, ещё не отданное в пару */
    uint32_t tdiff, last_rx, last_tx;
    bool need_ack, fin_rx, fin_tx, waiter;
    uint16_t fin_seq;
    int connected;              /* для utp_connect: 0 ждём, 1 есть, -1 нет */
} Conn;

static Conn *s_c[MAXC];
static SDL_mutex *s_lock;
static int s_udp = -1, s_lsock = -1;
static struct sockaddr_in s_lo;
static UtpAcceptFn s_accept;
static UtpStats s_st;

static uint32_t now_us(void)
{
    uint64_t c = SDL_GetPerformanceCounter(), f = SDL_GetPerformanceFrequency();
    return (uint32_t)(c / f * 1000000u + (c % f) * 1000000u / f);
}
static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static bool seq_le(uint16_t a, uint16_t b) { return (int16_t)(a - b) <= 0; }

static void nbio(int fd)   /* на PS4 работает SO_NBIO, в обычных системах — fcntl (так модуль проверяется на Mac) */
{
    int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_NBIO_, &on, sizeof on);
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
}
static void nodelay(int fd) { int on = 1; setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on); }

/* Пара сокетов через loopback: вызывать под s_lock — accept забирает именно наш connect. */
static bool make_pair(int *eng, int *user)
{
    int u = net_connect_sa(&s_lo, 1000);
    if (u < 0) return false;
    int e = accept(s_lsock, NULL, NULL);
    if (e < 0) { close(u); return false; }
    net_nosigpipe(e);
    nodelay(u); nodelay(e); nbio(e);
    *eng = e; *user = u;
    return true;
}

static void send_raw(Conn *c, uint8_t type, uint16_t seq, const uint8_t *pay, int len)
{
    uint8_t b[HDR + 2 + 8 + MAXPAY];
    uint32_t buffered = (uint32_t)(c->pl - c->po);
    uint32_t wnd = buffered < RECV_CAP ? RECV_CAP - buffered : 0;
    int ext_len = 0;
    uint8_t mask[8] = { 0 };
    bool any = false;
    for (int i = 0; i < 64; i++) {   /* selective ACK: бит i — пакет ack+2+i уже у нас */
        uint16_t s = (uint16_t)(c->ack + 2 + i);
        if (c->rqh[s % RWIN]) { mask[i / 8] |= (uint8_t)(1u << (i % 8)); any = true; }
    }
    b[0] = (uint8_t)(type << 4 | 1);
    b[1] = any ? 1 : 0;
    put16(b + 2, type == ST_SYN ? c->rid : c->sid);
    put32(b + 4, now_us());
    put32(b + 8, c->tdiff);
    put32(b + 12, wnd);
    put16(b + 16, seq);
    put16(b + 18, c->ack);
    if (any) { b[HDR] = 0; b[HDR + 1] = 8; memcpy(b + HDR + 2, mask, 8); ext_len = 10; }
    if (len) memcpy(b + HDR + ext_len, pay, (size_t)len);
    sendto(s_udp, b, (size_t)(HDR + ext_len + len), 0, (struct sockaddr *)&c->sa, sizeof c->sa);
    s_st.tx++;
    if (!wnd) s_st.wnd0++;
    c->last_tx = SDL_GetTicks();
}

static void queue(Conn *c, uint8_t type, const uint8_t *pay, int len)
{
    Out *o = &c->out[c->nout++];
    o->seq = c->seq++;
    o->type = type; o->len = len; o->tries = 0;
    o->pay = len ? malloc((size_t)len) : NULL;
    if (len) memcpy(o->pay, pay, (size_t)len);
    send_raw(c, type, o->seq, o->pay, len);
    o->sent_ms = SDL_GetTicks();
}

static void drop_out(Conn *c, int i) { free(c->out[i].pay); c->out[i] = c->out[--c->nout]; }

static void conn_kill(Conn *c)
{
    if (c->st == CS_DEAD) return;
    c->st = CS_DEAD;
    if (c->connected == 0) c->connected = -1;
    if (c->efd >= 0) { close(c->efd); c->efd = -1; }
}

static void free_conn(int i)
{
    Conn *c = s_c[i];
    for (int k = 0; k < c->nout; k++) free(c->out[k].pay);
    for (int k = 0; k < RWIN; k++) free(c->rq[k]);
    free(c->pend);
    free(c);
    s_c[i] = NULL;
}

static Conn *new_conn(const struct sockaddr_in *sa)
{
    for (int i = 0; i < MAXC; i++)
        if (!s_c[i]) {
            Conn *c = calloc(1, sizeof *c);
            if (!c) return NULL;
            c->sa = *sa;
            c->efd = -1;
            c->last_rx = c->last_tx = SDL_GetTicks();
            s_c[i] = c;
            return c;
        }
    return NULL;
}

static bool same_addr(const struct sockaddr_in *a, const struct sockaddr_in *b)
{
    return a->sin_addr.s_addr == b->sin_addr.s_addr && a->sin_port == b->sin_port;
}

static void deliver(Conn *c, const uint8_t *p, int n)
{
    if (!n) return;
    if (c->po && c->po == c->pl) c->po = c->pl = 0;
    if (c->pl + (size_t)n > c->pcap) {
        if (c->po) { memmove(c->pend, c->pend + c->po, c->pl - c->po); c->pl -= c->po; c->po = 0; }
        if (c->pl + (size_t)n > c->pcap) {
            size_t cap = c->pcap ? c->pcap * 2 : 65536;
            while (cap < c->pl + (size_t)n) cap *= 2;
            uint8_t *np = realloc(c->pend, cap);
            if (!np) { conn_kill(c); return; }
            c->pend = np; c->pcap = cap;
        }
    }
    memcpy(c->pend + c->pl, p, (size_t)n);
    c->pl += (size_t)n;
}

static void on_packet(const uint8_t *b, int n, const struct sockaddr_in *from)
{
    if (n < HDR || (b[0] & 0x0f) != 1) return;   /* не uTP */
    uint8_t type = b[0] >> 4;
    if (type > ST_SYN) return;
    s_st.rx++;
    uint16_t id = get16(b + 2), seq = get16(b + 16), ack = get16(b + 18);
    uint32_t ts = get32(b + 4);
    const uint8_t *sack = NULL;
    int sackl = 0, p = HDR;
    for (uint8_t e = b[1]; e; ) {
        if (p + 2 > n) return;
        uint8_t ne = b[p], l = b[p + 1];
        if (p + 2 + l > n) return;
        if (e == 1) { sack = b + p + 2; sackl = l; }
        p += 2 + l;
        e = ne;
    }
    const uint8_t *pay = b + p;
    int plen = n - p;

    if (type == ST_SYN) {
        for (int i = 0; i < MAXC; i++) {   /* повтор SYN — повторяем ответ */
            Conn *c = s_c[i];
            if (c && c->st != CS_DEAD && same_addr(&c->sa, from) && c->sid == id) { send_raw(c, ST_STATE, c->seq, NULL, 0); return; }
        }
        if (!s_accept) return;
        Conn *c = new_conn(from);
        if (!c) return;
        c->rid = (uint16_t)(id + 1); c->sid = id;
        c->seq = (uint16_t)rand(); c->ack = seq;
        c->tdiff = now_us() - ts;
        c->st = CS_CONNECTED;
        int ufd;
        if (!make_pair(&c->efd, &ufd)) { conn_kill(c); return; }
        send_raw(c, ST_STATE, c->seq, NULL, 0);
        s_accept(ufd, from);
        return;
    }

    Conn *c = NULL;
    for (int i = 0; i < MAXC && !c; i++)
        if (s_c[i] && s_c[i]->st != CS_DEAD && s_c[i]->rid == id && same_addr(&s_c[i]->sa, from)) c = s_c[i];
    if (!c) return;
    c->last_rx = SDL_GetTicks();
    c->tdiff = now_us() - ts;
    if (type == ST_RESET) { conn_kill(c); return; }

    if (c->st == CS_SYN_SENT) {
        if (type != ST_STATE) { conn_kill(c); return; }   /* FIN в ответ на SYN — пир отказал */
        c->st = CS_CONNECTED;
        c->ack = (uint16_t)(seq - 1);   /* первый пакет данных пира придёт с этим seq */
        c->connected = 1;
    }

    for (int i = 0; i < c->nout; )   /* подтверждено всё до ack включительно */
        if (seq_le(c->out[i].seq, ack)) drop_out(c, i); else i++;
    for (int bit = 0; sack && bit < sackl * 8; bit++)
        if (sack[bit / 8] & (1u << (bit % 8)))
            for (int i = 0; i < c->nout; i++)
                if (c->out[i].seq == (uint16_t)(ack + 2 + bit)) { drop_out(c, i); break; }

    if (type == ST_DATA || type == ST_FIN) {
        if (type == ST_FIN) { c->fin_rx = true; c->fin_seq = seq; }
        int d = (int16_t)(seq - (uint16_t)(c->ack + 1));
        if (d < 0) s_st.dup++; else if (d >= RWIN) s_st.beyond++; else if (d > 0) s_st.ooo++;
        if (d >= 0 && d < RWIN && !c->rqh[seq % RWIN]) {
            c->rqh[seq % RWIN] = 1;
            c->rql[seq % RWIN] = (uint16_t)plen;
            c->rq[seq % RWIN] = plen ? malloc((size_t)plen) : NULL;
            if (plen) memcpy(c->rq[seq % RWIN], pay, (size_t)plen);
        }
        for (;;) {   /* всё, что теперь идёт подряд, — в буфер для пира */
            uint16_t nx = (uint16_t)(c->ack + 1);
            if (!c->rqh[nx % RWIN]) break;
            deliver(c, c->rq[nx % RWIN], c->rql[nx % RWIN]);
            free(c->rq[nx % RWIN]); c->rq[nx % RWIN] = NULL; c->rqh[nx % RWIN] = 0;
            c->ack = nx;
        }
        c->need_ack = true;
    }
}

static void service(Conn *c, bool readable, uint32_t now)
{
    if (c->st == CS_CONNECTED && readable && !c->fin_tx && c->nout < OUTQ) {
        uint8_t buf[MAXPAY];
        int r = (int)recv(c->efd, buf, sizeof buf, 0);
        if (r > 0) queue(c, ST_DATA, buf, r);
        else if (r == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) { queue(c, ST_FIN, NULL, 0); c->fin_tx = true; }
    }
    if (c->st == CS_DEAD) return;
    if (c->pl > c->po && c->efd >= 0) {
        bool was_full = c->pl - c->po >= RECV_CAP / 2;
        int w = (int)send(c->efd, c->pend + c->po, c->pl - c->po, 0);
        if (w > 0) c->po += (size_t)w;
        else if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK) { conn_kill(c); return; }
        if (was_full && c->pl - c->po < RECV_CAP / 2) c->need_ack = true;   /* окно снова открыто — сообщаем */
    }
    if (c->need_ack) { send_raw(c, ST_STATE, c->seq, NULL, 0); c->need_ack = false; }

    for (int i = 0; i < c->nout; i++) {   /* повторы: 0.5 с, дальше вдвое, до 4 с */
        Out *o = &c->out[i];
        uint32_t rto = 500u << (o->tries < 3 ? o->tries : 3);
        if (now - o->sent_ms < rto) continue;
        if (++o->tries > (o->type == ST_SYN ? 3 : 8)) { conn_kill(c); return; }
        send_raw(c, o->type, o->seq, o->pay, o->len);
        o->sent_ms = now;
        s_st.retrans++;
    }
    if (c->st == CS_CONNECTED && now - c->last_rx > 30000) { conn_kill(c); return; }   /* пир пропал */
    if (c->st == CS_CONNECTED && now - c->last_tx > 10000) send_raw(c, ST_STATE, c->seq, NULL, 0);
    if (c->fin_rx && c->ack == c->fin_seq && c->pl == c->po) { conn_kill(c); return; }   /* пир закрыл, всё отдали */
    if (c->fin_tx && !c->nout) conn_kill(c);
}

static int engine(void *ud)
{
    (void)ud;
    for (;;) {
        fd_set r, w;
        FD_ZERO(&r); FD_ZERO(&w);
        FD_SET(s_udp, &r);
        int maxfd = s_udp;
        SDL_LockMutex(s_lock);
        for (int i = 0; i < MAXC; i++) {
            Conn *c = s_c[i];
            if (!c || c->efd < 0) continue;
            if (c->st == CS_CONNECTED && !c->fin_tx && c->nout < OUTQ) FD_SET(c->efd, &r);
            if (c->pl > c->po) FD_SET(c->efd, &w);
            if (c->efd > maxfd) maxfd = c->efd;
        }
        SDL_UnlockMutex(s_lock);
        struct timeval tv = { 0, 20000 };
        int sel = select(maxfd + 1, &r, &w, NULL, &tv);

        SDL_LockMutex(s_lock);
        if (sel > 0 && FD_ISSET(s_udp, &r))
            for (int k = 0; k < 256; k++) {
                uint8_t b[2048];
                struct sockaddr_in from;
                socklen_t fl = sizeof from;
                int n = (int)recvfrom(s_udp, b, sizeof b, 0, (struct sockaddr *)&from, &fl);
                if (n <= 0) break;
                on_packet(b, n, &from);
            }
        uint32_t now = SDL_GetTicks();
        for (int i = 0; i < MAXC; i++) {
            Conn *c = s_c[i];
            if (!c) continue;
            if (c->st != CS_DEAD) service(c, sel > 0 && c->efd >= 0 && FD_ISSET(c->efd, &r), now);
            if (c->st == CS_DEAD && !c->waiter) free_conn(i);
        }
        SDL_UnlockMutex(s_lock);
    }
    return 0;
}

int utp_init(uint16_t port, UtpAcceptFn on_accept)
{
    if (s_udp >= 0) return 0;
    s_lock = SDL_CreateMutex();
    s_accept = on_accept;

    s_lsock = socket(AF_INET, SOCK_STREAM, 0);
    memset(&s_lo, 0, sizeof s_lo);
    s_lo.sin_family = AF_INET;
    s_lo.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t ll = sizeof s_lo;
    if (s_lsock < 0 || bind(s_lsock, (struct sockaddr *)&s_lo, sizeof s_lo) != 0 || listen(s_lsock, 8) != 0 ||
        getsockname(s_lsock, (struct sockaddr *)&s_lo, &ll) != 0) {
        log_printf("utp: loopback errno %d", errno);
        return -1;
    }

    int u = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    int big = 2 << 20;
    setsockopt(u, SOL_SOCKET, SO_RCVBUF, &big, sizeof big);
    if (u < 0 || bind(u, (struct sockaddr *)&sa, sizeof sa) != 0) {
        log_printf("utp: bind udp %d errno %d", port, errno);
        if (u >= 0) close(u);
        return -1;
    }
    nbio(u);
    s_udp = u;
    SDL_Thread *th = thread_big(engine, "utp", NULL);
    if (!th) { log_printf("utp: нет потока"); return -1; }
    SDL_DetachThread(th);
    log_printf("utp: слушаем udp %d", port);
    return 0;
}

int utp_connect(const struct sockaddr_in *sa, int timeout_ms)
{
    if (s_udp < 0) return -1;
    SDL_LockMutex(s_lock);
    Conn *c = new_conn(sa);
    int ufd = -1;
    if (c && !make_pair(&c->efd, &ufd)) { conn_kill(c); c = NULL; }
    if (!c) { SDL_UnlockMutex(s_lock); return -1; }
    c->waiter = true;
    c->rid = (uint16_t)rand();
    c->sid = (uint16_t)(c->rid + 1);
    c->seq = 1;
    c->st = CS_SYN_SENT;
    queue(c, ST_SYN, NULL, 0);
    SDL_UnlockMutex(s_lock);

    uint32_t deadline = SDL_GetTicks() + (uint32_t)timeout_ms;
    int res;
    for (;;) {
        SDL_LockMutex(s_lock);
        res = c->connected;
        if (res == 0 && (int32_t)(SDL_GetTicks() - deadline) >= 0) { conn_kill(c); res = -1; }
        if (res) c->waiter = false;   /* дальше соединением владеет движок */
        SDL_UnlockMutex(s_lock);
        if (res) break;
        SDL_Delay(20);
    }
    if (res < 0) { close(ufd); errno = ETIMEDOUT; return -1; }
    return ufd;
}

void utp_stats(UtpStats *out)
{
    if (s_udp < 0) { memset(out, 0, sizeof *out); return; }
    SDL_LockMutex(s_lock);
    *out = s_st;
    out->conns = 0; out->buffered = 0;
    for (int i = 0; i < MAXC; i++)
        if (s_c[i] && s_c[i]->st == CS_CONNECTED) { out->conns++; out->buffered += (uint32_t)(s_c[i]->pl - s_c[i]->po); }
    SDL_UnlockMutex(s_lock);
}
