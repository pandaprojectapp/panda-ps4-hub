#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
#include <sys/time.h>
#include <sys/stat.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/socket.h>

#include <SDL.h>
#include <mbedtls/sha1.h>

#include "bt/bt.h"
#include "bt/bencode.h"
#include "bt/dht.h"
#include "net/upnp.h"
#include "sys/vfs.h"
#include "net/utp.h"
#include "net/net.h"
#include "net/tls.h"
#include "net/url.h"
#include "sys/log.h"
#include "sys/config.h"
#include "sys/fs.h"
#include "sys/job.h"
#include "app.h"

#define BLOCK_SIZE   16384
#define LISTEN_PORT  6881
#define MAX_INCOMING 20
#define MAX_PEERS    200
#define WORKERS      40         /* потолок одновременных исходящих попыток (в настройках bt_conns); каждый — поток */
#define PIPELINE     64          /* блоков по 16 КБ в полёте на одного пира — 1 МБ, минимум */
#define PIPELINE_MAX 250         /* потолок: uTorrent и многие клиенты держат очередь запросов до 255 */
#define STALL_MS     (5 * 60 * 1000)
#define REANNOUNCE_MS (3 * 60 * 1000)   /* трекеры и DHT — долго (~40 с), поэтому редко */
#define RECYCLE_MS   (15 * 1000)       /* список пиров кончился — через 15 с идём по нему заново */
#define MEM_BUDGET   (256u << 20)  /* кусков в памяти (качаются + ждут записи) не больше стольких байт */
#define STALL_BLK_MS 30000       /* пир разрешил качать, запросы висят, а блоков нет столько — рвём */
#define STATE_NAME   ".ps4hub-state"
#define WQ           16      /* кусков в очереди на запись (до 64 МБ памяти) */

static SDL_SpinLock s_pid_init;
static char s_peer_id[21];

static const char *bt_peer_id(void)
{
    SDL_AtomicLock(&s_pid_init);
    if (!s_peer_id[0]) {
        static const char alnum[] = "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";
        memcpy(s_peer_id, "-PH0200-", 8);
        for (int i = 8; i < 20; i++) s_peer_id[i] = alnum[(unsigned)rand() % (sizeof alnum - 1)];
        s_peer_id[20] = 0;
    }
    SDL_AtomicUnlock(&s_pid_init);
    return s_peer_id;
}

int sceSystemServicePowerTick(void);

struct Peer;
struct BtTorrent {
    char     name[256];
    char     dir[512];
    uint32_t piece_len;
    uint32_t piece_count;
    unsigned char *piece_hashes;
    BtFile  *files;
    bool    *file_want;
    int      file_count;
    uint64_t total;          /* байт к скачиванию (только выбранные файлы) */
    uint64_t done;
    unsigned char info_hash[20];
    char     announce[8][600];
    int      announce_count;
    uint8_t *have;
    uint8_t *want;
    uint8_t *inflight;
    BtState  state;
    char     error[256];
    int      peers_connected;
    double   speed;
    volatile bool stop;
    volatile bool seed;      /* докачав, не останавливаться, а раздавать (bt_seed) */
    double     up_speed;     /* отдача, байт/с */
    uint64_t   lp_rx, lp_done, lp_waste, lp_tx;   /* прошлые значения для log_stats */

    volatile int incoming;    /* живых входящих соединений */
    volatile int useless;     /* пиры без нужных кусков: признак раздачи без сида */
    SDL_mutex *lock;
    volatile int lock_at;     /* отладка: строка, где взяли lock последним */
    SDL_Thread *manager;
    unsigned   speed_mark;
    uint64_t   speed_bytes;
    char       conn_ip[WORKERS + MAX_INCOMING][4];   /* с кем уже соединены — второе соединение пир рвёт */
    int        conn_n;
    struct Peer *conn_pe[WORKERS + MAX_INCOMING];      /* для статистики по пирам */
    uint64_t   rx_bytes;     /* всё, что пришло блоками (включая выброшенное) */
    uint64_t   wasted;       /* блоки недокачанных кусков, выброшенные при обрыве/choke */
    int        hash_fail;
    uint32_t   wr_ms, wr_max, wr_n;   /* запись кусков на диск */
    /* Очередь записи: запись куска на USB идёт секундами (exFAT дозаполняет нулями до места записи),
     * поэтому пишет отдельный поток, а пир сразу качает дальше. */
    struct { uint32_t p, sz; unsigned char *buf; } wq[WQ];
    int        wq_n;
    bool       wq_quit;
    SDL_cond  *wq_cv;
    SDL_Thread *writer;
    VfsFile  **fp;           /* открытые файлы раздачи: открывать на каждый кусок дорого (окно GoldHEN, сеть) */
    VfsFile  **rfp;          /* те же файлы на чтение — для отдачи */
    SDL_mutex *io;           /* rfp */
    int        inflight_n;   /* кусков с битом inflight — бюджет памяти */
    uint32_t  *hlog;         /* записанные куски по порядку — воркеры рассылают по ним HAVE */
    int        hlog_n;
    uint64_t   tx_bytes;     /* отдано блоками */
    unsigned   state_saved;  /* SDL_GetTicks последнего сохранения прогресса */
    char       pex[64][6];   /* пиры от PeX, менеджер забирает их в общий список */
    int        pex_n;
    UtpStats   lp_utp;
};

/* ---------- метаданные ---------- */

static bool ensure_dir(const char *p) { return vfs_is_net(p) ? vfs_mkdir(p, NULL, 0) : fs_mkdir_p(p); }

/* Маленький файл целиком (прогресс раздачи) — на любом хранилище. */
static void *vfs_read_all(const char *path, size_t *n)
{
    VfsFile *f = vfs_open(path, VFS_READ, NULL, 0);
    if (!f) return NULL;
    long long sz = vfs_fsize(f);
    char *b = sz >= 0 && sz < (64 << 20) ? malloc((size_t)sz + 1) : NULL;
    if (b && vfs_pread(f, b, (int)sz, 0) != (int)sz) { free(b); b = NULL; }
    vfs_close(f);
    if (b) *n = (size_t)sz;
    return b;
}

static void vfs_write_all(const char *path, const void *b, size_t n)
{
    char err[160] = "";
    VfsFile *f = vfs_open(path, VFS_WRITE, err, sizeof err);
    if (!f || vfs_pwrite(f, b, (int)n, 0) != (int)n) log_printf("bt: прогресс не записан: %s", f ? "ошибка записи" : err);
    vfs_close(f);
}

static void sanitize(char *s)
{
    for (; *s; s++) {
        if (*s == '/' || *s == '\\' || *s == ':' || *s == '*' || *s == '?' ||
            *s == '"' || *s == '<' || *s == '>' || *s == '|') *s = '_';
    }
}

BtTorrent *bt_parse(const char *data, size_t len, const char *download_dir, bool flat)
{
    BenNode *root = ben_parse(data, len);
    if (!root || root->type != BEN_DICT) { ben_free(root); return NULL; }

    BenNode *info = ben_dict_get(root, "info");
    if (!info) { ben_free(root); return NULL; }

    BtTorrent *t = calloc(1, sizeof *t);
    t->lock = SDL_CreateMutex();
    t->wq_cv = SDL_CreateCond();
    t->io = SDL_CreateMutex();

    BenNode *nm = ben_dict_get(info, "name");
    snprintf(t->name, sizeof t->name, "%s", nm && nm->str ? nm->str : "torrent");
    sanitize(t->name);

    BenNode *pl = ben_dict_get(info, "piece length");
    BenNode *pcs = ben_dict_get(info, "pieces");
    if (!pl || pl->type != BEN_INT || pl->num <= 0 || pl->num > (64 << 20) ||
        !pcs || pcs->type != BEN_STR || pcs->len < 20 || (pcs->len % 20) != 0) {
        bt_free(t); ben_free(root); return NULL;
    }
    t->piece_len = (uint32_t)pl->num;
    t->piece_count = (uint32_t)(pcs->len / 20);
    t->piece_hashes = malloc(pcs->len);
    memcpy(t->piece_hashes, pcs->str, pcs->len);

    /* info_hash — SHA-1 исходных байт словаря info, как его видят трекер и пиры */
    mbedtls_sha1((const unsigned char *)info->raw, info->raw_len, t->info_hash);

    if (flat) snprintf(t->dir, sizeof t->dir, "%s", download_dir);   /* папка уже своя у игры */
    else snprintf(t->dir, sizeof t->dir, "%s/%s", download_dir, t->name);
    ensure_dir(t->dir);

    BenNode *files = ben_dict_get(info, "files");
    if (files && files->type == BEN_LIST) {
        int n = 0;
        for (BenNode *f = files->child; f; f = f->next) n++;
        t->files = calloc((size_t)n, sizeof *t->files);
        uint64_t off = 0;
        int i = 0;
        for (BenNode *f = files->child; f && i < n; f = f->next) {
            BenNode *l = ben_dict_get(f, "length");
            BenNode *p = ben_dict_get(f, "path");
            if (!l || !p) continue;
            char rel[512] = "";
            for (BenNode *seg = p->child; seg; seg = seg->next) {
                if (seg->str) {
                    sanitize(seg->str);
                    strncat(rel, seg->str, sizeof rel - strlen(rel) - 2);
                    strncat(rel, "/", sizeof rel - strlen(rel) - 2);
                }
            }
            if (rel[0]) rel[strlen(rel) - 1] = 0;
            snprintf(t->files[i].path, sizeof t->files[i].path, "%s", rel);
            t->files[i].length = (uint64_t)l->num;
            t->files[i].offset = off;
            off += (uint64_t)l->num;
            i++;
        }
        t->file_count = i;
        t->total = off;
    } else {
        BenNode *l = ben_dict_get(info, "length");
        t->files = calloc(1, sizeof *t->files);
        snprintf(t->files[0].path, sizeof t->files[0].path, "%s", t->name);
        t->files[0].length = l ? (uint64_t)l->num : 0;
        t->files[0].offset = 0;
        t->file_count = 1;
        t->total = t->files[0].length;
    }
    if (t->file_count <= 0 || t->piece_count == 0) { bt_free(t); ben_free(root); return NULL; }

    BenNode *ann = ben_dict_get(root, "announce-list");
    t->announce_count = 0;
    if (ann && ann->type == BEN_LIST) {
        for (BenNode *tier = ann->child; tier; tier = tier->next)
            for (BenNode *a = tier->child; a && t->announce_count < 8; a = a->next)
                if (a->str) snprintf(t->announce[t->announce_count++], 600, "%s", a->str);
    }
    BenNode *a0 = ben_dict_get(root, "announce");
    if (a0 && a0->str && t->announce_count < 8)
        snprintf(t->announce[t->announce_count++], 600, "%s", a0->str);
    bool has_rt = false;
    for (int i = 0; i < t->announce_count; i++) has_rt |= strstr(t->announce[i], "t-ru.org") != NULL;
    if (!has_rt && t->announce_count < 8) snprintf(t->announce[t->announce_count++], 600, "http://bt.t-ru.org/ann");

    size_t bm = t->piece_count / 8 + 1;
    t->have = calloc(bm, 1);
    t->want = calloc(bm, 1);
    t->inflight = calloc(bm, 1);
    t->hlog = calloc(t->piece_count + 1, sizeof *t->hlog);
    t->file_want = calloc((size_t)t->file_count + 1, sizeof *t->file_want);
    t->fp = calloc((size_t)t->file_count + 1, sizeof *t->fp);
    t->rfp = calloc((size_t)t->file_count + 1, sizeof *t->rfp);
    bt_select(t, NULL, -1);
    t->state = BT_IDLE;
    ben_free(root);
    log_printf("torrent '%s': %d files, %u pieces", t->name, t->file_count, t->piece_count);
    return t;
}

void bt_free(BtTorrent *t)
{
    if (!t) return;
    bt_stop(t);
    SDL_DestroyMutex(t->lock);
    SDL_DestroyCond(t->wq_cv);
    SDL_DestroyMutex(t->io);
    free(t->fp);
    free(t->rfp);
    free(t->hlog);
    free(t->piece_hashes);
    free(t->files);
    free(t->have);
    free(t->want);
    free(t->inflight);
    free(t->file_want);
    free(t);
}

BtState bt_state(const BtTorrent *t) { return t->state; }
float bt_progress(const BtTorrent *t) { return t->total ? (float)t->done / (float)t->total : 0; }
double bt_speed(const BtTorrent *t) { return t->speed; }
const char *bt_name(const BtTorrent *t) { return t->name; }
const char *bt_error(const BtTorrent *t) { return t->error; }
uint64_t bt_done_bytes(const BtTorrent *t) { return t->done; }
uint64_t bt_up_bytes(const BtTorrent *t) { return t->tx_bytes; }
double bt_up_speed(const BtTorrent *t) { return t->up_speed; }
void bt_seed(BtTorrent *t, bool on) { t->seed = on; }
uint64_t bt_total_bytes(const BtTorrent *t) { return t->total; }
int bt_peers(const BtTorrent *t) { return t->peers_connected; }
const char *bt_dir(const BtTorrent *t) { return t->dir; }
int bt_file_count(const BtTorrent *t) { return t->file_count; }
const char *bt_file_path(const BtTorrent *t, int i) { return (i >= 0 && i < t->file_count) ? t->files[i].path : ""; }
uint64_t bt_file_size(const BtTorrent *t, int i) { return (i >= 0 && i < t->file_count) ? t->files[i].length : 0; }
void bt_file_full(const BtTorrent *t, int i, char *out, int sz)
{
    if (i < 0 || i >= t->file_count) { snprintf(out, sz, "%s", t->dir); return; }
    snprintf(out, sz, "%s/%s", t->dir, t->files[i].path);
}

static bool bit(const uint8_t *m, uint32_t p) { return m[p / 8] & (1u << (p % 8)); }
static void bit_set(uint8_t *m, uint32_t p) { m[p / 8] |= (uint8_t)(1u << (p % 8)); }
static void bit_clr(uint8_t *m, uint32_t p) { m[p / 8] &= (uint8_t)~(1u << (p % 8)); }

#define TLOCK(t) do { SDL_LockMutex((t)->lock); (t)->lock_at = __LINE__; } while (0)

static uint32_t piece_size(const BtTorrent *t, uint32_t p)
{
    uint64_t all = t->files[t->file_count - 1].offset + t->files[t->file_count - 1].length;
    uint64_t left = all - (uint64_t)p * t->piece_len;
    return (uint32_t)(left < t->piece_len ? left : t->piece_len);
}

/* Качаем только куски, задевающие выбранные файлы. idx == NULL — все файлы. */
void bt_select(BtTorrent *t, const int *idx, int n)
{
    TLOCK(t);
    for (int i = 0; i < t->file_count; i++) t->file_want[i] = (idx == NULL);
    for (int k = 0; idx && k < n; k++)
        if (idx[k] >= 0 && idx[k] < t->file_count) t->file_want[idx[k]] = true;
    memset(t->want, 0, t->piece_count / 8 + 1);
    t->total = 0;
    t->done = 0;
    for (int i = 0; i < t->file_count; i++) {
        BtFile *f = &t->files[i];
        if (!t->file_want[i] || !f->length) continue;
        uint32_t a = (uint32_t)(f->offset / t->piece_len);
        uint32_t b = (uint32_t)((f->offset + f->length - 1) / t->piece_len);
        for (uint32_t p = a; p <= b && p < t->piece_count; p++) bit_set(t->want, p);
    }
    for (uint32_t p = 0; p < t->piece_count; p++)
        if (bit(t->want, p)) {
            t->total += piece_size(t, p);
            if (bit(t->have, p)) t->done += piece_size(t, p);
        }
    SDL_UnlockMutex(t->lock);
}

/* ---------- запись ---------- */

/* Текст ошибки записи по errno. Начинается с «Ошибка записи» — по этим словам dl.c отличает её от «нет пиров». */
static void write_error(BtTorrent *t, int e, uint64_t off)
{
    const char *why;
    if (vfs_is_net(t->dir)) why = "сетевое хранилище перестало принимать файлы — проверьте, что компьютер или NAS включён, на нём есть место и папка доступна на запись";
    else if (e == ENOSPC) why = "на диске закончилось место";
    else if (e == EFBIG || (e == EINVAL && off >= 0xFFFFFFFFull)) why = "диск в FAT32 не держит файлы больше 4 ГБ — отформатируйте его в exFAT (Настройки → USB)";
    else if (e == EROFS || e == EACCES || e == EPERM) why = "диск защищён от записи";
    else if (e == EIO || e == ENXIO || e == ENODEV || e == ENOENT || e == EBADF) why = "диск отключился или сбоит — проверьте USB-кабель и разъём";
    else { snprintf(t->error, sizeof t->error, "Ошибка записи на диск (errno %d)", e); return; }
    snprintf(t->error, sizeof t->error, "Ошибка записи: %s", why);
}

static bool write_at(BtTorrent *t, uint64_t off, const char *data, size_t len)
{
    while (len) {
        size_t before = len;
        for (int i = 0; i < t->file_count; i++) {
            BtFile *f = &t->files[i];
            if (off < f->offset || off >= f->offset + f->length) continue;
            uint64_t in = off - f->offset;
            size_t n = (size_t)((f->length - in) < len ? (f->length - in) : len);
            if (!t->file_want[i]) { off += n; data += n; len -= n; break; }  /* чужой файл раздачи не создаём */
            VfsFile *fp = t->fp[i];
            if (!fp) {
                char full[900];
                bt_file_full(t, i, full, sizeof full);
                /* создать подкаталоги */
                char *slash = full + strlen(t->dir) + 1;
                for (char *c = slash; *c; c++) if (*c == '/') { *c = 0; ensure_dir(full); *c = '/'; }
                fp = vfs_open(full, VFS_UPDATE, NULL, 0);
                if (!fp) return false;
                t->fp[i] = fp;
            }
            if (vfs_pwrite(fp, data, (int)n, (long long)in) != (int)n) return false;
            off += n; data += n; len -= n;
            break;
        }
        if (len == before) break;
    }
    return true;
}

/* ---------- трекер ---------- */

/* читает кусок с диска (для докачки); false — файла нет или он короче */
static bool read_at(BtTorrent *t, uint64_t off, unsigned char *data, size_t len)
{
    while (len) {
        size_t before = len;
        for (int i = 0; i < t->file_count; i++) {
            BtFile *f = &t->files[i];
            if (off < f->offset || off >= f->offset + f->length) continue;
            uint64_t in = off - f->offset;
            size_t n = (size_t)((f->length - in) < len ? (f->length - in) : len);
            char full[900];
            bt_file_full(t, i, full, sizeof full);
            VfsFile *fp = vfs_open(full, VFS_READ, NULL, 0);
            if (!fp) return false;
            int r = vfs_pread(fp, data, (int)n, (long long)in);
            vfs_close(fp);
            if (r != (int)n) return false;
            off += n; data += n; len -= n;
            break;
        }
        if (len == before) return false;
    }
    return true;
}

/* Прогресс: info_hash, число кусков, битовая карта have. Пишется после записи кусков (с fflush),
 * поэтому всё отмеченное в нём уже на диске. */
static void state_path(const BtTorrent *t, char *out, int sz) { snprintf(out, (size_t)sz, "%s/" STATE_NAME, t->dir); }

static void state_save(BtTorrent *t)
{
    uint32_t bm = t->piece_count / 8 + 1;
    unsigned char *b = malloc(24 + bm);
    if (!b) return;
    memcpy(b, t->info_hash, 20);
    memcpy(b + 20, &t->piece_count, 4);
    TLOCK(t);
    memcpy(b + 24, t->have, bm);
    SDL_UnlockMutex(t->lock);
    char path[600];
    state_path(t, path, sizeof path);
    vfs_write_all(path, b, 24 + bm);
    free(b);
}

/* true — прогресс взят из файла, хеши не пересчитываем. Куски, у которых файл короче нужного, не берём. */
static bool state_load(BtTorrent *t)
{
    char path[600];
    state_path(t, path, sizeof path);
    size_t n = 0;
    unsigned char *b = (unsigned char *)vfs_read_all(path, &n);
    uint32_t bm = t->piece_count / 8 + 1, pc = 0;
    if (b && n == 24 + bm) memcpy(&pc, b + 20, 4);
    if (!b || n != 24 + bm || memcmp(b, t->info_hash, 20) || pc != t->piece_count) { free(b); return false; }
    long long *fsz = malloc(sizeof *fsz * (size_t)t->file_count);
    if (!fsz) { free(b); return false; }
    for (int i = 0; i < t->file_count; i++) {
        char full[900];
        bt_file_full(t, i, full, sizeof full);
        fsz[i] = t->file_want[i] ? vfs_size(full) : -1;
    }
    int ok = 0;
    for (uint32_t p = 0; p < t->piece_count; p++) {
        if (!bit(b + 24, p) || !bit(t->want, p) || bit(t->have, p)) continue;
        uint64_t a = (uint64_t)p * t->piece_len, e = a + piece_size(t, p);
        bool on_disk = true;
        for (int i = 0; i < t->file_count && on_disk; i++) {
            BtFile *f = &t->files[i];
            if (!f->length || f->offset >= e || f->offset + f->length <= a) continue;
            uint64_t need = (e < f->offset + f->length ? e : f->offset + f->length) - f->offset;
            if (t->file_want[i] && fsz[i] < (long long)need) on_disk = false;
        }
        if (!on_disk) continue;
        TLOCK(t);
        bit_set(t->have, p);
        t->done += piece_size(t, p);
        SDL_UnlockMutex(t->lock);
        ok++;
    }
    free(fsz); free(b);
    log_printf("bt resume: %d pieces from saved progress, no recheck", ok);
    return true;
}

/* Докачка: сверяем с хешами то, что уже лежит на диске. */
static void check_existing(BtTorrent *t)
{
    if (state_load(t)) return;
    bool any = false;
    for (int i = 0; i < t->file_count; i++) {
        char full[900];
        bt_file_full(t, i, full, sizeof full);
        if (t->file_want[i] && vfs_size(full) > 0) any = true;
    }
    if (!any) return;
    t->state = BT_CHECK;
    unsigned char *buf = malloc(t->piece_len);
    if (!buf) return;
    int ok = 0;
    for (uint32_t p = 0; p < t->piece_count && !t->stop; p++) {
        if (!bit(t->want, p) || bit(t->have, p)) continue;
        uint32_t sz = piece_size(t, p);
        if (!read_at(t, (uint64_t)p * t->piece_len, buf, sz)) continue;
        unsigned char h[20];
        mbedtls_sha1(buf, sz, h);
        if (memcmp(h, t->piece_hashes + (size_t)p * 20, 20)) continue;
        TLOCK(t);
        bit_set(t->have, p);
        t->done += sz;
        SDL_UnlockMutex(t->lock);
        ok++;
    }
    free(buf);
    log_printf("bt check: %d pieces already on disk", ok);
    if (ok) state_save(t);   /* иначе после перезапуска проверка хешей пойдёт заново */
}

/* ---------- трекер ---------- */

static void url_encode(const unsigned char *in, size_t len, char *out, size_t outsz)
{
    static const char *hex = "0123456789ABCDEF";
    size_t j = 0;
    for (size_t i = 0; i < len && j + 3 < outsz; i++) {
        unsigned char c = in[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '.' || c == '-' || c == '_' || c == '~') out[j++] = (char)c;
        else { out[j++] = '%'; out[j++] = hex[c >> 4]; out[j++] = hex[c & 15]; }
    }
    out[j] = 0;
}

/* Добавляет пиров трекера в peers[] без повторов; возвращает новое число пиров. */
static int announce(BtTorrent *t, const char *tracker, char peers[][6], int have_n, int max_peers, bool first)
{
    Url u;
    if (strncmp(tracker, "http", 4) || url_parse(tracker, &u) != 0) {
        log_printf("announce %s: неизвестная схема", tracker);
        return have_n;
    }
    /* трекер rutracker без passkey отвечает 404; «?magnet» — его анонимный режим (так делают PS4Store/PS4Torrent) */
    if (strstr(u.host, "t-ru.org") && !strchr(u.path, '?') && strlen(u.path) + strlen(g_cfg.rt_pk) + 9 < sizeof u.path) {
        if (g_cfg.rt_pk[0]) strcat(strcat(u.path, "?pk="), g_cfg.rt_pk);
        else strcat(u.path, "?magnet");
    }

    char ih[128], pid[128];
    url_encode(t->info_hash, 20, ih, sizeof ih);
    url_encode((const unsigned char *)bt_peer_id(), 20, pid, sizeof pid);

    char path[1400];
    snprintf(path, sizeof path,
             "%s%cinfo_hash=%s&peer_id=%s&port=6881&uploaded=%llu&downloaded=%llu&left=%llu"
             "&compact=1&no_peer_id=1&numwant=200%s",
             u.path, strchr(u.path, '?') ? '&' : '?', ih, pid,
             (unsigned long long)t->tx_bytes, (unsigned long long)t->done, (unsigned long long)(t->total - t->done),
             first ? "&event=started" : "");

    int fd = net_connect(u.host, u.port, 10000);
    if (fd < 0) { log_printf("announce %s: нет соединения", tracker); return have_n; }
    struct timeval tv = { 15, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    TlsConn *tls = NULL;
    if (!strcmp(u.scheme, "https")) {
        tls = tls_open(fd, u.host);
        if (!tls) { close(fd); return have_n; }
    }

    char req[2200];
    int rl = snprintf(req, sizeof req,
                      "GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: qBittorrent/4.6.2\r\n"
                      "Accept-Encoding: identity\r\nConnection: close\r\n\r\n", path, u.host);
    if (tls) tls_write(tls, req, (size_t)rl); else send(fd, req, (size_t)rl, 0);

    char *buf = malloc(256 * 1024);
    size_t len = 0;
    for (;;) {
        char tmp[8192];
        int r = tls ? tls_read(tls, tmp, sizeof tmp) : (int)recv(fd, tmp, sizeof tmp, 0);
        if (r <= 0) break;
        if (len + (size_t)r > 256 * 1024 - 1) break;
        memcpy(buf + len, tmp, (size_t)r);
        len += (size_t)r;
    }
    if (tls) tls_close(tls);
    close(fd);
    buf[len] = 0;

    int code = 0;
    sscanf(buf, "HTTP/%*s %d", &code);
    char *body = strstr(buf, "\r\n\r\n");
    int before = have_n;
    if (body) {
        body += 4;
        BenNode *root = ben_parse(body, len - (size_t)(body - buf));
        if (root) {
            BenNode *fail = ben_dict_get(root, "failure reason");
            if (fail && fail->str) log_printf("announce %s: отказ: %.200s", tracker, fail->str);
            BenNode *plist = ben_dict_get(root, "peers");
            if (plist && plist->type == BEN_STR) {
                for (size_t i = 0; i + 6 <= plist->len && have_n < max_peers; i += 6) {
                    if (!memcmp(plist->str + i, "\0\0\0\0", 4)) continue;
                    bool dup = false;
                    for (int k = 0; k < have_n && !dup; k++) dup = !memcmp(peers[k], plist->str + i, 6);
                    if (!dup) memcpy(peers[have_n++], plist->str + i, 6);
                }
            } else if (plist && plist->type == BEN_LIST) {   /* некомпактный список */
                for (BenNode *pe = plist->child; pe && have_n < max_peers; pe = pe->next) {
                    BenNode *ip = ben_dict_get(pe, "ip"), *port = ben_dict_get(pe, "port");
                    struct in_addr a;
                    if (!ip || !ip->str || !port || inet_pton(AF_INET, ip->str, &a) != 1) continue;
                    uint16_t pn = htons((uint16_t)port->num);
                    memcpy(peers[have_n], &a, 4);
                    memcpy(peers[have_n] + 4, &pn, 2);
                    have_n++;
                }
            }
            ben_free(root);
        } else log_printf("announce %s: HTTP %d, не bencode: %.120s", tracker, code, body);
    } else log_printf("announce %s: пустой ответ", tracker);
    free(buf);
    log_printf("announce %s -> HTTP %d, +%d пиров", tracker, code, have_n - before);
    return have_n;
}

/* ---------- peer ---------- */

static int read_exact(int fd, void *buf, size_t len)
{
    size_t got = 0;
    while (got < len) {
        int r = (int)recv(fd, (char *)buf + got, len - got, 0);
        if (r <= 0) return -1;
        got += (size_t)r;
    }
    return 0;
}

static int send_all(int fd, const void *buf, size_t len)
{
    size_t sent = 0;
    while (sent < len) {
        int r = (int)send(fd, (const char *)buf + sent, len - sent, 0);
        if (r <= 0) return -1;
        sent += (size_t)r;
    }
    return 0;
}

typedef struct Peer {
    BtTorrent *t;
    char ip[6];
    int fd_in;              /* >= 0 — входящее соединение, рукопожатие уже прочитано */
    uint8_t *bits;          /* куски, которые есть у пира */
    bool ext;               /* пир понимает расширения (BEP 10) — шлём ему запрос PeX */
    bool utp;               /* соединение по uTP, а не TCP */
    volatile uint64_t rx;   /* байт блоков от этого пира */
    uint64_t tx;            /* байт блоков этому пиру */
    uint64_t rx_prev;       /* rx на прошлой строке статистики */
    volatile int qd;        /* блоков запрошено и не пришло */
    volatile int nsl;       /* кусков в работе */
    volatile int sock;      /* fd соединения (-1 — нет): при остановке менеджер будит зависший recv/send */
    volatile bool finished;
    SDL_Thread *thread;
} Peer;

static bool queued(const BtTorrent *t, uint32_t p)
{
    for (int i = 0; i < t->wq_n; i++) if (t->wq[i].p == p) return true;
    return false;
}

/* Свободный нужный кусок, который есть у пира; помечаем «в работе».
 * Свободных нет — endgame: берём чужой незаконченный (mine — свои куски, их не дублируем). */
static uint32_t take_piece(BtTorrent *t, const uint8_t *peer_bits, const uint32_t *mine, int nmine)
{
    TLOCK(t);
    uint32_t p = t->piece_count;
    if ((uint64_t)t->inflight_n * t->piece_len < MEM_BUDGET || t->inflight_n < 2) {
        for (p = 0; p < t->piece_count; p++)
            if (bit(t->want, p) && !bit(t->have, p) && !bit(t->inflight, p) && bit(peer_bits, p)) break;
        if (p < t->piece_count) { bit_set(t->inflight, p); t->inflight_n++; }
    }
    if (p >= t->piece_count && (uint64_t)t->inflight_n * t->piece_len < MEM_BUDGET) {
        bool any_free = false;
        for (uint32_t q = 0; q < t->piece_count && !any_free; q++)
            any_free = bit(t->want, q) && !bit(t->have, q) && !bit(t->inflight, q);
        for (uint32_t q = 0; !any_free && q < t->piece_count; q++) {
            if (!bit(t->want, q) || bit(t->have, q) || !bit(peer_bits, q) || queued(t, q)) continue;
            bool own = false;
            for (int i = 0; i < nmine; i++) own |= mine[i] == q;
            if (!own) { p = q; break; }
        }
    }
    SDL_UnlockMutex(t->lock);
    return p;
}

static void release_piece(BtTorrent *t, uint32_t p)
{
    TLOCK(t);
    if (bit(t->inflight, p)) { bit_clr(t->inflight, p); t->inflight_n--; }
    SDL_UnlockMutex(t->lock);
}

/* Одно сообщение протокола; 0 — keep-alive. Возвращает тип или -1. */
static int read_msg(int fd, unsigned char **msg, uint32_t *ml)
{
    unsigned char lenb[4];
    if (read_exact(fd, lenb, 4) != 0) return -1;
    uint32_t l = ntohl(*(uint32_t *)lenb);
    *msg = NULL; *ml = l;
    if (l == 0) return 0;
    if (l > 4 * 1024 * 1024) return -1;
    *msg = malloc(l);
    if (!*msg || read_exact(fd, *msg, l) != 0) { free(*msg); *msg = NULL; return -1; }
    return 1;
}

static void on_have(Peer *pe, const unsigned char *m, uint32_t ml)
{
    BtTorrent *t = pe->t;
    if (m[0] == 4 && ml >= 5) {                       /* have */
        uint32_t idx; memcpy(&idx, m + 1, 4); idx = ntohl(idx);
        if (idx < t->piece_count) bit_set(pe->bits, idx);
    } else if (m[0] == 5) {                           /* bitfield: в протоколе кусок 0 — старший бит (0x80), у нас — младший */
        for (uint32_t p = 0; p < t->piece_count && p / 8 < ml - 1; p++)
            if (m[1 + p / 8] & (0x80u >> (p % 8))) bit_set(pe->bits, p);
    } else if (m[0] == 20 && ml > 2 && m[1] == 1) {   /* ut_pex (наш id 1): пиры этой раздачи от самого пира */
        BenNode *root = ben_parse((const char *)m + 2, ml - 2);
        BenNode *add = root ? ben_dict_get(root, "added") : NULL;
        if (add && add->type == BEN_STR) {
            TLOCK(t);
            for (size_t i = 0; i + 6 <= add->len && t->pex_n < 64; i += 6) memcpy(t->pex[t->pex_n++], add->str + i, 6);
            SDL_UnlockMutex(t->lock);
        }
        ben_free(root);
    }
}

/* Блок с диска для отдачи. Только из записанных кусков (have) — writer сделал fflush до have. */
static bool read_block(BtTorrent *t, uint64_t off, unsigned char *data, size_t len)
{
    SDL_LockMutex(t->io);
    bool ok = true;
    while (len && ok) {
        ok = false;
        for (int i = 0; i < t->file_count; i++) {
            BtFile *f = &t->files[i];
            if (off < f->offset || off >= f->offset + f->length) continue;
            uint64_t in = off - f->offset;
            size_t n = (size_t)((f->length - in) < len ? (f->length - in) : len);
            if (!t->rfp[i]) {
                char full[900];
                bt_file_full(t, i, full, sizeof full);
                t->rfp[i] = vfs_open(full, VFS_READ, NULL, 0);
            }
            VfsFile *fp = t->rfp[i];
            ok = fp && vfs_pread(fp, data, (int)n, (long long)in) == (int)n;
            off += n; data += n; len -= n;
            break;
        }
    }
    SDL_UnlockMutex(t->io);
    return ok;
}

/* Общий на все раздачи лимит отдачи. */
static SDL_atomic_t s_up_bytes;
static SDL_atomic_t s_up_sec;

/* Общий лимит приёма: воркер, принявший блок сверх лимита секунды, ждёт следующую.
 * Пока он не читает сокет, пир упирается в окно TCP и сам притормаживает. */
static SDL_atomic_t s_dn_bytes;
static SDL_atomic_t s_dn_sec;
static void dn_throttle(BtTorrent *t, uint32_t len)
{
    for (;;) {
        int now = (int)(SDL_GetTicks() / 1000);
        int sec = SDL_AtomicGet(&s_dn_sec);
        if (now != sec && SDL_AtomicCAS(&s_dn_sec, sec, now)) SDL_AtomicSet(&s_dn_bytes, 0);
        if (g_cfg.bt_down <= 0 || SDL_AtomicGet(&s_dn_bytes) < g_cfg.bt_down * 1024 || t->stop) break;
        SDL_Delay(20);
    }
    SDL_AtomicAdd(&s_dn_bytes, (int)len);
}

/* Сообщения, на которые отвечаем в любом состоянии: interested, request, have/bitfield/PeX.
 * -1 — не смогли отправить. */
static int on_msg(Peer *pe, int fd, const unsigned char *m, uint32_t ml, bool *unchoking)
{
    BtTorrent *t = pe->t;
    if (m[0] == 2) {                                   /* interested: даём качать у нас */
        if (*unchoking || g_cfg.bt_up < 0) return 0;   /* отдача выключена в настройках */
        unsigned char u[5] = { 0, 0, 0, 1, 1 };
        *unchoking = true;
        return send_all(fd, u, sizeof u);
    }
    if (m[0] == 6 && ml >= 13) {                       /* request */
        uint32_t p, off, len;
        memcpy(&p, m + 1, 4); memcpy(&off, m + 5, 4); memcpy(&len, m + 9, 4);
        p = ntohl(p); off = ntohl(off); len = ntohl(len);
        if (!*unchoking || p >= t->piece_count || len == 0 || len > 2 * BLOCK_SIZE) return 0;
        if (off > piece_size(t, p) || len > piece_size(t, p) - off) return 0;
        TLOCK(t);
        bool have = bit(t->have, p);
        SDL_UnlockMutex(t->lock);
        int now = (int)(SDL_GetTicks() / 1000);
        int sec = SDL_AtomicGet(&s_up_sec);
        if (now != sec && SDL_AtomicCAS(&s_up_sec, sec, now)) SDL_AtomicSet(&s_up_bytes, 0);
        /* shortcut: над лимитом запрос просто пропускаем (пир перезапросит), без честного choke */
        if (!have || (g_cfg.bt_up > 0 && SDL_AtomicAdd(&s_up_bytes, (int)len) > g_cfg.bt_up * 1024)) return 0;
        unsigned char *b = malloc(13 + len);
        if (!b) return 0;
        uint32_t l = htonl(9 + len);
        memcpy(b, &l, 4); b[4] = 7; memcpy(b + 5, m + 1, 8);
        if (!read_block(t, (uint64_t)p * t->piece_len + off, b + 13, len)) { free(b); return 0; }
        int r = send_all(fd, b, 13 + len);
        free(b);
        if (r == 0) { TLOCK(t); t->tx_bytes += len; SDL_UnlockMutex(t->lock); pe->tx += len; }
        return r;
    }
    on_have(pe, m, ml);
    return 0;
}

/* HAVE на куски, записанные после *sent; пиру, у которого кусок есть, не шлём. */
static int send_haves(Peer *pe, int fd, int *sent)
{
    BtTorrent *t = pe->t;
    while (*sent < t->hlog_n) {
        uint32_t p = t->hlog[(*sent)++];
        if (bit(pe->bits, p)) continue;
        unsigned char h[9] = { 0, 0, 0, 5, 4 };
        uint32_t n = htonl(p);
        memcpy(h + 5, &n, 4);
        if (send_all(fd, h, sizeof h)) return -1;
    }
    return 0;
}

static int request(int fd, uint32_t p, uint32_t off, uint32_t len)
{
    unsigned char req[17];
    uint32_t l = htonl(13), idx = htonl(p), bo = htonl(off), bl = htonl(len);
    memcpy(req, &l, 4);
    req[4] = 6;
    memcpy(req + 5, &idx, 4);
    memcpy(req + 9, &bo, 4);
    memcpy(req + 13, &bl, 4);
    return send_all(fd, req, sizeof req);
}

/* Кусок в работе у пира. Их держим несколько, чтобы запросы следующего уходили, пока доходит текущий:
 * иначе на каждом стыке кусков канал стоит пустой целый RTT плюс хеш и запись. */
typedef struct { uint32_t p, sz, nblk, sent, got; unsigned char *buf; uint8_t *have_blk; } Slot;
#define SLOTS 8

/* 0 — кусок записан, -2 — не сошёлся хеш, -4 — ошибка диска. */
static int finish_piece(BtTorrent *t, Slot *s)
{
    unsigned char hash[20];
    mbedtls_sha1(s->buf, s->sz, hash);
    if (memcmp(hash, t->piece_hashes + (size_t)s->p * 20, 20) != 0) {
        TLOCK(t); t->hash_fail++; SDL_UnlockMutex(t->lock);
        return -2;
    }
    TLOCK(t);
    if (bit(t->have, s->p)) { SDL_UnlockMutex(t->lock); return 0; }   /* endgame: опоздали, другой пир уже скачал */
    while (t->wq_n == WQ) { SDL_UnlockMutex(t->lock); SDL_Delay(5); TLOCK(t); }   /* диск не успевает — ждём, память не резиновая */
    if (t->error[0]) { SDL_UnlockMutex(t->lock); return -4; }
    t->wq[t->wq_n].p = s->p; t->wq[t->wq_n].sz = s->sz; t->wq[t->wq_n].buf = s->buf;
    t->wq_n++;
    s->buf = NULL;            /* буфер теперь у писателя; кусок остаётся «в работе», пока не записан */
    SDL_CondBroadcast(t->wq_cv);
    SDL_UnlockMutex(t->lock);
    return 0;
}

/* Пишет куски из очереди, младшие первыми (меньше дыр в файле). Выходит, когда очередь пуста и wq_quit. */
static int writer(void *ud)
{
    BtTorrent *t = ud;
    TLOCK(t);
    for (;;) {
        /* без SDL_CondWait: на консоли после него поток записи выходил, не отпустив lock, и менеджер ждал вечно */
        while (!t->wq_n && !t->wq_quit) { SDL_UnlockMutex(t->lock); SDL_Delay(5); TLOCK(t); }
        if (!t->wq_n) break;
        int k = 0;
        for (int i = 1; i < t->wq_n; i++) if (t->wq[i].p < t->wq[k].p) k = i;
        uint32_t p = t->wq[k].p, sz = t->wq[k].sz;
        unsigned char *buf = t->wq[k].buf;
        bool failed = t->error[0] != 0;
        SDL_UnlockMutex(t->lock);
        uint32_t w0 = SDL_GetTicks();
        bool dup = bit(t->have, p);   /* endgame: этот кусок уже записал другой пир */
        errno = 0;
        bool wok = !failed && (dup || write_at(t, (uint64_t)p * t->piece_len, (const char *)buf, sz));
        int werr = errno;
        uint32_t wd = SDL_GetTicks() - w0;
        free(buf);
        TLOCK(t);
        t->wq[k] = t->wq[--t->wq_n];
        t->wr_ms += wd; t->wr_n++;
        if (wd > t->wr_max) t->wr_max = wd;
        if (wok && !dup) {
            bit_set(t->have, p); t->done += sz; t->hlog[t->hlog_n++] = p;
        }
        else if (!wok && !failed) { write_error(t, werr, (uint64_t)p * t->piece_len); log_printf("bt: %s", t->error); }
        if (bit(t->inflight, p)) { bit_clr(t->inflight, p); t->inflight_n--; }
        SDL_CondBroadcast(t->wq_cv);
        if (wok && !dup && SDL_GetTicks() - t->state_saved >= 5000) {
            t->state_saved = SDL_GetTicks();
            SDL_UnlockMutex(t->lock);
            state_save(t);
            TLOCK(t);
        }
    }
    t->wq_quit = false;
    SDL_UnlockMutex(t->lock);
    log_printf("bt wr: очередь пуста, закрываем файлы");
    for (int i = 0; i < t->file_count; i++) if (t->fp[i]) { vfs_close(t->fp[i]); t->fp[i] = NULL; }
    state_save(t);
    SDL_LockMutex(t->io);
    for (int i = 0; i < t->file_count; i++) if (t->rfp[i]) { vfs_close(t->rfp[i]); t->rfp[i] = NULL; }
    SDL_UnlockMutex(t->io);
    return 0;
}

static void drop_slots(BtTorrent *t, Slot *sl, int *ns)
{
    uint64_t lost = 0;
    for (int i = 0; i < *ns; i++) {
        lost += (uint64_t)sl[i].got * BLOCK_SIZE;
        release_piece(t, sl[i].p);
        free(sl[i].buf);
        free(sl[i].have_blk);
    }
    TLOCK(t); t->wasted += lost; SDL_UnlockMutex(t->lock);
    *ns = 0;
}

static bool ip_claim(BtTorrent *t, struct Peer *pe)
{
    const char *ip = pe->ip;
    TLOCK(t);
    bool ok = t->conn_n < (int)(sizeof t->conn_ip / sizeof t->conn_ip[0]);
    for (int i = 0; i < t->conn_n && ok; i++) ok = memcmp(t->conn_ip[i], ip, 4) != 0;
    if (ok) { t->conn_pe[t->conn_n] = pe; memcpy(t->conn_ip[t->conn_n++], ip, 4); }
    SDL_UnlockMutex(t->lock);
    return ok;
}

static void ip_release(BtTorrent *t, const char *ip)
{
    TLOCK(t);
    for (int i = 0; i < t->conn_n; i++)
        if (!memcmp(t->conn_ip[i], ip, 4)) { --t->conn_n; memcpy(t->conn_ip[i], t->conn_ip[t->conn_n], 4); t->conn_pe[i] = t->conn_pe[t->conn_n]; break; }
    SDL_UnlockMutex(t->lock);
}

static bool all_done(BtTorrent *t);

#define SEED_IDLE_MS (3 * 60 * 1000)   /* раздача: пир столько ничего не просит — отпускаем слот */

static bool peer_is_seed(const BtTorrent *t, const Peer *pe)
{
    for (uint32_t p = 0; p < t->piece_count; p++) if (!bit(pe->bits, p)) return false;
    return true;
}

/* Раздача: у нас всё есть — только отвечаем на запросы пира. Возвращает причину выхода. */
static const char *serve(Peer *pe, int fd, bool *unchoking, int *hsent)
{
    BtTorrent *t = pe->t;
    static const unsigned char not_int[5] = { 0, 0, 0, 1, 3 };
    if (send_all(fd, not_int, sizeof not_int)) return "io error";
    unsigned idle = SDL_GetTicks();
    while (!t->stop) {
        if (send_haves(pe, fd, hsent)) return "io error";
        if (peer_is_seed(t, pe)) return "peer is seed too";
        unsigned char *m; uint32_t ml;
        int r = read_msg(fd, &m, &ml);
        if (r < 0) return "closed";
        if (r > 0) {
            uint64_t tx0 = pe->tx;
            int e = on_msg(pe, fd, m, ml, unchoking);
            free(m);
            if (e) return "io error";
            if (pe->tx != tx0) idle = SDL_GetTicks();
        }
        if (SDL_GetTicks() - idle >= SEED_IDLE_MS) return "idle";
    }
    return "stop";
}

static int peer_worker(void *ud)
{
    Peer *pe = ud;
    BtTorrent *t = pe->t;

    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    memcpy(&sa.sin_addr.s_addr, pe->ip, 4);
    memcpy(&sa.sin_port, pe->ip + 4, 2);   /* порт в compact-формате уже в сетевом порядке */
    char who[32];
    snprintf(who, sizeof who, "%s%s:%u", pe->fd_in >= 0 ? "in " : "", inet_ntoa(sa.sin_addr), ntohs(sa.sin_port));
    if (!ip_claim(t, pe)) {   /* уже соединены с этим пиром */
        if (pe->fd_in >= 0) close(pe->fd_in);
        goto gone;
    }

    unsigned char hs[68];
    hs[0] = 19;
    memcpy(hs + 1, "BitTorrent protocol", 19);
    memset(hs + 20, 0, 8);
    hs[25] = 0x10;   /* поддерживаем протокол расширений — ради PeX */
    memcpy(hs + 28, t->info_hash, 20);
    memcpy(hs + 48, bt_peer_id(), 20);

    int fd = pe->fd_in;
    if (fd < 0) {   /* как libtorrent: сначала uTP, потом TCP */
        fd = g_cfg.bt_utp ? utp_connect(&sa, 3000) : -1;
        pe->utp = fd >= 0;
        if (fd < 0) fd = net_connect_sa(&sa, 5000);
        if (fd < 0) { log_printf("peer %s: connect errno %d", who, errno); ip_release(t, pe->ip); goto gone; }
    }
    TLOCK(t); pe->sock = fd; SDL_UnlockMutex(t->lock);
    struct timeval tv = { 20, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);

    unsigned char rh[68];
    errno = 0;   /* 0 в журнале — пир сам закрыл соединение */
    bool hs_ok = pe->fd_in >= 0
        ? send_all(fd, hs, sizeof hs) == 0   /* входящий: чужое рукопожатие уже сверено */
        : (send_all(fd, hs, sizeof hs) == 0 && read_exact(fd, rh, sizeof rh) == 0 &&
           !memcmp(rh + 28, t->info_hash, 20));
    if (!hs_ok) {
        log_printf("peer %s%s: handshake failed errno %d", who, pe->utp ? " utp" : "", errno);
        TLOCK(t); pe->sock = -1; SDL_UnlockMutex(t->lock);
        close(fd); ip_release(t, pe->ip); goto gone;
    }

    TLOCK(t);
    t->peers_connected++;
    SDL_UnlockMutex(t->lock);

    if (pe->fd_in < 0) pe->ext = rh[25] & 0x10;
    if (pe->ext && g_cfg.bt_pex) {   /* расширенное рукопожатие: ut_pex у нас под id 1; без него пир PeX не шлёт */
        static const char eh[] = "d1:md6:ut_pexi1eee";
        unsigned char msg[6 + sizeof eh - 1];
        uint32_t l = htonl((uint32_t)(2 + sizeof eh - 1));
        memcpy(msg, &l, 4); msg[4] = 20; msg[5] = 0;
        memcpy(msg + 6, eh, sizeof eh - 1);
        send_all(fd, msg, sizeof msg);
    }

    /* bitfield: что у нас уже есть (кусок 0 — старший бит) */
    int hsent;
    {
        uint32_t bl = (t->piece_count + 7) / 8;
        unsigned char *bf = calloc(1, 5 + bl);
        TLOCK(t);
        hsent = t->hlog_n;
        bool any = false;
        for (uint32_t p = 0; bf && p < t->piece_count; p++)
            if (bit(t->have, p)) { bf[5 + p / 8] |= (unsigned char)(0x80u >> (p % 8)); any = true; }
        SDL_UnlockMutex(t->lock);
        uint32_t l = htonl(1 + bl);
        if (bf) { memcpy(bf, &l, 4); bf[4] = 5; }
        if (bf && any) send_all(fd, bf, 5 + bl);
        free(bf);
    }
    bool unchoking = false;   /* мы разрешили пиру качать у нас */
    const char *why = "stop";
    int got = 0;
    if (t->seed && all_done(t)) { why = serve(pe, fd, &unchoking, &hsent); goto out_seed; }

    unsigned char interested[5] = { 0, 0, 0, 1, 2 };
    send_all(fd, interested, sizeof interested);

    bool unchoked = false;
    int fails = 0, ns = 0;
    Slot sl[SLOTS];
    /* очередь запросов по скорости пира: ~2 с его отдачи. 1 МБ при RTT 100 мс — потолок 10 МБ/с */
    uint32_t pipe = PIPELINE, pipe_t = SDL_GetTicks();
    uint64_t pipe_rx = pe->rx;
    unsigned last_blk = SDL_GetTicks();
    while (!t->stop && fails < 3) {
        while (!t->stop && !unchoked) {
            unsigned char *m; uint32_t ml;
            int r = read_msg(fd, &m, &ml);
            if (r < 0) { why = "closed while choked"; goto out; }
            if (r == 0) continue;
            if (m[0] == 1) { unchoked = true; last_blk = SDL_GetTicks(); }
            else if (on_msg(pe, fd, m, ml, &unchoking)) { free(m); why = "io error"; goto out; }
            free(m);
            if (send_haves(pe, fd, &hsent)) { why = "io error"; goto out; }
        }
        if (t->stop) break;

        if (send_haves(pe, fd, &hsent)) { why = "io error"; break; }
        /* endgame: кусок уже скачал другой пир — бросаем его блоки */
        for (int i = 0; i < ns; i++) {
            TLOCK(t);
            bool done = bit(t->have, sl[i].p);
            SDL_UnlockMutex(t->lock);
            if (done) { free(sl[i].buf); free(sl[i].have_blk); sl[i--] = sl[--ns]; }
        }
        /* очередь запросов: новый кусок берём, только когда все блоки взятых уже запрошены */
        uint32_t inflight = 0;
        for (int i = 0; i < ns; i++) inflight += sl[i].sent - sl[i].got;
        for (;;) {
            Slot *s = NULL;
            for (int i = 0; i < ns && !s; i++) if (sl[i].sent < sl[i].nblk) s = &sl[i];
            if (!s) {
                if (ns == SLOTS) break;
                uint32_t mine[SLOTS];
                for (int i = 0; i < ns; i++) mine[i] = sl[i].p;
                uint32_t p = take_piece(t, pe->bits, mine, ns);
                if (p >= t->piece_count) break;
                s = &sl[ns];
                s->p = p; s->sz = piece_size(t, p); s->nblk = (s->sz + BLOCK_SIZE - 1) / BLOCK_SIZE;
                s->sent = s->got = 0;
                s->buf = malloc(s->sz);
                s->have_blk = calloc((s->nblk + 7) / 8, 1);
                if (!s->buf || !s->have_blk) { free(s->buf); free(s->have_blk); release_piece(t, p); break; }
                ns++;
            }
            if (inflight >= pipe) break;
            uint32_t off = s->sent * BLOCK_SIZE;
            if (request(fd, s->p, off, (s->sz - off) < BLOCK_SIZE ? (s->sz - off) : BLOCK_SIZE) != 0) { why = "io error"; goto out; }
            s->sent++; inflight++;
        }
        pe->qd = (int)inflight; pe->nsl = ns;
        if (SDL_GetTicks() - pipe_t >= 1000) {
            uint64_t want = (pe->rx - pipe_rx) * 2000 / (SDL_GetTicks() - pipe_t) / BLOCK_SIZE;
            pipe = want < PIPELINE ? PIPELINE : want > PIPELINE_MAX ? PIPELINE_MAX : (uint32_t)want;
            pipe_rx = pe->rx; pipe_t = SDL_GetTicks();
        }
        if (!ns && t->seed && all_done(t)) { why = serve(pe, fd, &unchoking, &hsent); break; }   /* докачали — раздаём */
        if (!ns) { why = "no wanted pieces"; t->useless++; break; }   /* у пира нет ничего нужного */
        if (inflight && SDL_GetTicks() - last_blk >= STALL_BLK_MS) { why = "stalled"; break; }   /* держит куски и молчит */

        unsigned char *m; uint32_t ml;
        int r = read_msg(fd, &m, &ml);
        if (r < 0) { why = "io error"; break; }
        if (r == 0) continue;
        if (m[0] == 0) { drop_slots(t, sl, &ns); unchoked = false; }   /* choke: пир сбросил наши запросы */
        else if (m[0] == 1) last_blk = SDL_GetTicks();
        else if (m[0] == 7 && ml >= 9) {
            uint32_t pidx, poff;
            memcpy(&pidx, m + 1, 4); memcpy(&poff, m + 5, 4);
            pidx = ntohl(pidx); poff = ntohl(poff);
            uint32_t dlen = ml - 9;
            for (int i = 0; i < ns; i++) {
                Slot *s = &sl[i];
                if (s->p != pidx || poff > s->sz || dlen > s->sz - poff) continue;   /* без переполнения poff+dlen */
                uint32_t bidx = poff / BLOCK_SIZE;
                uint32_t exp = (s->sz - poff) < BLOCK_SIZE ? (s->sz - poff) : BLOCK_SIZE;
                if (poff % BLOCK_SIZE != 0 || dlen != exp || bidx >= s->nblk) continue;
                if (bit(s->have_blk, bidx)) break;
                bit_set(s->have_blk, bidx);
                memcpy(s->buf + poff, m + 9, dlen);
                s->got++;
                last_blk = SDL_GetTicks();
                TLOCK(t);
                t->speed_bytes += dlen;
                t->rx_bytes += dlen;
                SDL_UnlockMutex(t->lock);
                pe->rx += dlen;
                dn_throttle(t, dlen);
                if (s->got < s->nblk) break;
                int rc = finish_piece(t, s);
                if (rc) release_piece(t, s->p);
                free(s->buf);
                free(s->have_blk);
                sl[i] = sl[--ns];
                if (rc == -4) { free(m); why = "disk error"; goto out; }
                if (rc == -2) { fails++; why = "bad hash"; }
                else { fails = 0; got++; }
                break;
            }
        } else if (on_msg(pe, fd, m, ml, &unchoking)) { free(m); why = "io error"; break; }
        free(m);
    }
out:
    drop_slots(t, sl, &ns);
out_seed:
    {
        int have = 0;
        for (uint32_t i = 0; i < t->piece_count; i++) have += bit(pe->bits, i) ? 1 : 0;
        log_printf("peer %s%s: done, pieces %d, peer has %d/%u, %s", who, pe->utp ? " utp" : "", got, have, t->piece_count, why);
    }
    TLOCK(t);
    t->peers_connected--;
    pe->sock = -1;   /* до close: номер fd может тут же достаться другому сокету */
    SDL_UnlockMutex(t->lock);
    close(fd);
    ip_release(t, pe->ip);
gone:
    pe->finished = true;
    if (pe->fd_in >= 0) {   /* входящий воркер сам себя убирает */
        TLOCK(t);
        t->incoming--;
        SDL_UnlockMutex(t->lock);
        free(pe->bits);
        free(pe);
    }
    return 0;
}

/* ---------- входящие соединения ---------- */

#define MAX_ACTIVE 8
static BtTorrent *s_active[MAX_ACTIVE];
static SDL_mutex *s_active_lock;
static bool s_listening;

static void active_set(BtTorrent *t, bool on)
{
    SDL_LockMutex(s_active_lock);
    for (int i = 0; i < MAX_ACTIVE; i++) {
        if (on && !s_active[i]) { s_active[i] = t; break; }
        if (!on && s_active[i] == t) s_active[i] = NULL;
    }
    SDL_UnlockMutex(s_active_lock);
}

/* Входящее соединение (TCP или uTP): читаем рукопожатие, ищем торрент, отдаём воркеру. */
static void incoming(int fd, const struct sockaddr_in *from, bool utp)
{
    net_nosigpipe(fd);
    struct timeval tv = { 10, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    unsigned char rh[68];
    BtTorrent *t = NULL;
    if (read_exact(fd, rh, sizeof rh) == 0 && rh[0] == 19) {
        SDL_LockMutex(s_active_lock);
        for (int i = 0; i < MAX_ACTIVE && !t; i++)
            if (s_active[i] && !memcmp(s_active[i]->info_hash, rh + 28, 20)) t = s_active[i];
        if (t) {
            TLOCK(t);
            bool ok = !t->stop && (t->state == BT_DOWNLOAD || t->state == BT_SEED) && t->incoming < MAX_INCOMING;
            if (ok) t->incoming++;
            SDL_UnlockMutex(t->lock);
            if (!ok) t = NULL;
        }
        SDL_UnlockMutex(s_active_lock);
    }
    if (!t) { close(fd); return; }
    Peer *pe = calloc(1, sizeof *pe);
    pe->t = t;
    pe->fd_in = fd;
    pe->sock = -1;
    pe->ext = rh[25] & 0x10;
    pe->utp = utp;
    pe->bits = calloc(t->piece_count / 8 + 1, 1);
    memcpy(pe->ip, &from->sin_addr.s_addr, 4);
    memcpy(pe->ip + 4, &from->sin_port, 2);
    SDL_Thread *th = thread_small(peer_worker, "peer-in", pe);
    if (th) SDL_DetachThread(th);
    else { close(fd); free(pe->bits); free(pe); TLOCK(t); t->incoming--; SDL_UnlockMutex(t->lock); }
}

typedef struct { int fd; struct sockaddr_in from; } UtpIn;

static int utp_in_thread(void *ud)
{
    UtpIn *u = ud;
    incoming(u->fd, &u->from, true);
    free(u);
    return 0;
}

/* Зовётся из потока uTP — блокироваться нельзя, рукопожатие читаем в своём потоке. */
static void on_utp_accept(int fd, const struct sockaddr_in *from)
{
    UtpIn *u = malloc(sizeof *u);
    if (!u) { close(fd); return; }
    u->fd = fd; u->from = *from;
    SDL_Thread *th = thread_small(utp_in_thread, "utp-in", u);
    if (!th) { free(u); close(fd); return; }
    SDL_DetachThread(th);
}

static int listener(void *ud)
{
    if (g_cfg.bt_upnp) upnp_map_tcp(LISTEN_PORT, "Panda PS4 Hub");
    int srv = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons(LISTEN_PORT);
    if (bind(srv, (struct sockaddr *)&sa, sizeof sa) != 0 || listen(srv, 16) != 0) {
        log_printf("bt listen %d failed errno %d", LISTEN_PORT, errno);
        close(srv);
        return 0;
    }
    log_printf("bt listening %d", LISTEN_PORT);
    for (;;) {
        struct sockaddr_in from;
        socklen_t fl = sizeof from;
        int fd = accept(srv, (struct sockaddr *)&from, &fl);
        if (fd >= 0) incoming(fd, &from, false);
    }
    return 0;
}

/* Трекеры из торрента, затем публичные UDP-трекеры и DHT: у раздач с rutracker
   трекер без ключа отвечает 404, а сами раздачи не приватные — пиры есть в DHT. */
static bool all_done(BtTorrent *t);

static int gather_peers(BtTorrent *t, char peers[][6], int n, bool first)
{
    static const char *const PUBLIC[] = {
        "udp://tracker.opentrackr.org:1337/announce",
        "udp://open.stealth.si:80/announce",
        "udp://tracker.torrent.eu.org:451/announce",
        "udp://exodus.desync.com:6969/announce",
        "udp://open.demonii.com:1337/announce",
    };
    uint64_t left = t->total - t->done;
    /* при старте хватит первых пиров: качать начинаем сразу, остальных добирает фоновый сбор */
    #define ENOUGH (first && n >= 10)
    for (int i = 0; i < t->announce_count && !t->stop && !ENOUGH; i++) {
        if (!strncmp(t->announce[i], "udp://", 6))
            n = udp_announce(t->announce[i], t->info_hash, bt_peer_id(), left, peers, n, MAX_PEERS);
        else
            n = announce(t, t->announce[i], peers, n, MAX_PEERS, first);
    }
    for (size_t i = 0; i < sizeof PUBLIC / sizeof PUBLIC[0] && !t->stop && !ENOUGH; i++)
        n = udp_announce(PUBLIC[i], t->info_hash, bt_peer_id(), left, peers, n, MAX_PEERS);
    if (g_cfg.bt_dht && n < 50 && !t->stop && !all_done(t) && !ENOUGH) n = dht_get_peers(t->info_hash, peers, n, MAX_PEERS, 25000, &t->stop);
    #undef ENOUGH
    log_printf("bt peers total: %d", n);
    return n;
}

static bool all_done(BtTorrent *t)
{
    for (unsigned w0 = SDL_GetTicks(); SDL_TryLockMutex(t->lock) != 0; SDL_Delay(10))
        if (SDL_GetTicks() - w0 > 2000) { log_printf("bt: lock занят, взят в строке %d", t->lock_at); w0 = SDL_GetTicks(); }
    t->lock_at = __LINE__;
    bool ok = true;
    for (uint32_t p = 0; p < t->piece_count && ok; p++)
        if (bit(t->want, p) && !bit(t->have, p)) ok = false;
    SDL_UnlockMutex(t->lock);
    return ok;
}

/* Опрос трекеров и DHT идёт ~40 с — в своём потоке, чтобы менеджер не замирал. */
typedef struct { BtTorrent *t; char (*peers)[6]; int n; volatile bool done; SDL_Thread *th; } Gather;

static int gather_thread(void *ud)
{
    Gather *g = ud;
    g->n = gather_peers(g->t, g->peers, 0, false);
    g->done = true;
    return 0;
}

/* Добавить пиров в общий список без дублей; если он полон — выкинуть уже опрошенных. */
static int merge_peers(char (*peers)[6], int *npeers, int *next, char (*src)[6], int n)
{
    if (n && *npeers + n > MAX_PEERS && *next > 0) {
        memmove(peers, peers + *next, (size_t)(*npeers - *next) * 6);
        *npeers -= *next;
        *next = 0;
    }
    int before = *npeers;
    for (int k = 0; k < n; k++) *npeers = peers_add(peers, *npeers, MAX_PEERS, src[k]);
    return *npeers - before;
}

static void log_stats(BtTorrent *t, unsigned dt_ms, int npeers, int next, bool gathering)
{
    UtpStats pu = t->lp_utp, u;
    utp_stats(&u);
    char per[600] = "";
    TLOCK(t);
    uint64_t rx = t->rx_bytes, done = t->done, waste = t->wasted;
    int inflight = 0;
    for (uint32_t p = 0; p < t->piece_count; p++) inflight += bit(t->inflight, p) ? 1 : 0;
    for (int i = 0; i < t->conn_n; i++) {   /* по пирам: КБ/с за интервал, блоков в полёте, кусков в работе */
        struct Peer *pe = t->conn_pe[i];
        uint64_t r = pe->rx, d = r - pe->rx_prev;
        pe->rx_prev = r;
        struct in_addr a; memcpy(&a.s_addr, pe->ip, 4);
        snprintf(per + strlen(per), sizeof per - strlen(per), " %s%s=%lluK/%d/%d", inet_ntoa(a), pe->utp ? "u" : "",
                 (unsigned long long)(d * 1000 / (dt_ms ? dt_ms : 1) >> 10), pe->qd, pe->nsl);
    }
    uint32_t wr_avg = t->wr_n ? t->wr_ms / t->wr_n : 0, wr_max = t->wr_max;
    t->wr_ms = t->wr_n = t->wr_max = 0;
    int hf = t->hash_fail, conns = t->conn_n, wq = t->wq_n;
    uint64_t tx = t->tx_bytes;
    SDL_UnlockMutex(t->lock);
    #define KBS(x) (unsigned long long)((x) * 1000 / (dt_ms ? dt_ms : 1) >> 10)
    log_printf("stat done=%lluM rx=%lluK/s ok=%lluK/s waste+%lluK hashfail=%d inflight=%d conn=%d list=%d/%d%s "
               "disk avg=%ums max=%ums q=%d up=%lluK/s | utp c=%u rx+%u tx+%u retr+%u ooo+%u dup+%u beyond+%u wnd0+%u buf=%uK |%s",
               (unsigned long long)(done >> 20), KBS(rx - t->lp_rx), KBS(done - t->lp_done), (unsigned long long)((waste - t->lp_waste) >> 10),
               hf, inflight, conns, next, npeers, gathering ? " gather" : "", wr_avg, wr_max, wq, KBS(tx - t->lp_tx),
               u.conns, u.rx - pu.rx, u.tx - pu.tx, u.retrans - pu.retrans, u.ooo - pu.ooo, u.dup - pu.dup,
               u.beyond - pu.beyond, u.wnd0 - pu.wnd0, u.buffered >> 10, per);
    #undef KBS
    t->lp_rx = rx; t->lp_done = done; t->lp_waste = waste; t->lp_utp = u; t->lp_tx = tx;
}

static int manager(void *ud)
{
    BtTorrent *t = ud;
    check_existing(t);
    if (all_done(t) && !t->seed) { t->state = BT_DONE; return 0; }

    t->state = BT_TRACKER;
    char (*peers)[6] = calloc(MAX_PEERS, 6);   /* на куче, не в TLS */
    int npeers = 0, next = 0;
    npeers = gather_peers(t, peers, 0, true);
    if (npeers < 0) npeers = 0;
    if (npeers == 0 && !(t->seed && all_done(t))) {   /* раздаче хватит и входящих */
        snprintf(t->error, sizeof t->error, "Не нашлось ни одного пира (трекеры и DHT пусты)");
        t->state = BT_ERROR;
        free(peers);
        return 0;
    }

    t->state = BT_DOWNLOAD;
    t->writer = thread_big(writer, "bt-wr", t);
    if (!t->writer) {
        snprintf(t->error, sizeof t->error, "Ошибка записи: не запустился поток записи — перезапустите приложение");
        t->state = BT_ERROR;
        free(peers);
        return 0;
    }
    active_set(t, true);
    Peer *slot[WORKERS] = { 0 };
    unsigned now = SDL_GetTicks();
    unsigned last_announce = now - REANNOUNCE_MS, last_progress = now, last_cycle = now, last_stat = now, last_tick = 0;
    Gather g = { 0 };
    uint64_t last_done = t->done;
    t->speed_mark = now;

    uint64_t last_tx = t->tx_bytes;
    while (!t->stop && (t->seed || !all_done(t))) {
        if (t->state == BT_DOWNLOAD && t->seed && all_done(t)) { t->state = BT_SEED; log_printf("bt: скачано, раздаём"); }
        for (int i = 0; i < WORKERS; i++) {
            if (slot[i] && slot[i]->finished) {
                SDL_WaitThread(slot[i]->thread, NULL);
                free(slot[i]->bits);
                free(slot[i]);
                slot[i] = NULL;
            }
            if (!slot[i] && next < npeers && i < g_cfg.bt_conns) {
                Peer *pe = calloc(1, sizeof *pe);
                pe->t = t;
                pe->fd_in = -1;
                pe->sock = -1;
                pe->bits = calloc(t->piece_count / 8 + 1, 1);
                memcpy(pe->ip, peers[next++], 6);
                pe->thread = thread_small(peer_worker, "peer", pe);
                if (pe->thread) slot[i] = pe;
                else { free(pe->bits); free(pe); }
            }
        }

        /* новые пиры от PeX — в общий список; если он полон, выкидываем уже опрошенных */
        TLOCK(t);
        int added = merge_peers(peers, &npeers, &next, t->pex, t->pex_n);
        t->pex_n = 0;
        SDL_UnlockMutex(t->lock);
        if (added) log_printf("pex: +%d пиров", added);

        SDL_Delay(500);
        now = SDL_GetTicks();
        if (now - t->speed_mark >= 1000) {
            TLOCK(t);
            t->speed = (double)t->speed_bytes * 1000.0 / (double)(now - t->speed_mark);
            t->speed_bytes = 0;
            t->up_speed = (double)(t->tx_bytes - last_tx) * 1000.0 / (double)(now - t->speed_mark);
            last_tx = t->tx_bytes;
            SDL_UnlockMutex(t->lock);
            t->speed_mark = now;
        }
        if (t->done != last_done) { last_done = t->done; last_progress = now; }
        if (t->error[0]) break;   /* ошибка записи */

        /* список пиров кончился — идём по нему заново (уже соединённых воркер пропустит) */
        if (next >= npeers && now - last_cycle >= RECYCLE_MS) { next = 0; last_cycle = now; }
        if (now - last_tick >= 10000) { sceSystemServicePowerTick(); last_tick = now; }   /* не уходить в сон, пока качаем */
        if (now - last_stat >= 2000) { log_stats(t, now - last_stat, npeers, next, g.th != NULL); last_stat = now; }
        /* изредка — свежие пиры от трекеров и DHT, в фоне */
        if (!g.th && now - last_announce >= REANNOUNCE_MS) {
            g.t = t; g.done = false; g.n = 0;
            g.peers = calloc(MAX_PEERS, 6);
            g.th = g.peers ? thread_big(gather_thread, "bt-gather", &g) : NULL;
            if (!g.th) free(g.peers);
            log_printf("bt gather: старт");
            last_announce = now;
        }
        if (g.th && g.done) {
            SDL_WaitThread(g.th, NULL);
            g.th = NULL;
            int add = merge_peers(peers, &npeers, &next, g.peers, g.n);
            free(g.peers);
            log_printf("bt gather: %d пиров, новых %d, за %u мс", g.n, add, SDL_GetTicks() - last_announce);
            {   /* каких кусков не хватает — видно, у кого их нет */
                char miss[160] = "";
                int nm = 0;
                TLOCK(t);
                for (uint32_t p = 0; p < t->piece_count; p++)
                    if (bit(t->want, p) && !bit(t->have, p) && nm++ < 12)
                        snprintf(miss + strlen(miss), sizeof miss - strlen(miss), " %u", p);
                SDL_UnlockMutex(t->lock);
                log_printf("bt missing %d:%s", nm, miss);
            }
        }
        if (t->state != BT_SEED && now - last_progress >= STALL_MS && t->peers_connected == 0) {
            snprintf(t->error, sizeof t->error, t->useless
                     ? "Раздающих сейчас нет в сети (%llu из %llu МБ)"
                     : "Нет живых пиров (%llu из %llu МБ)",
                     (unsigned long long)(t->done >> 20), (unsigned long long)(t->total >> 20));
            break;
        }
    }

    bool was_stop = t->stop;
    t->stop = true;   /* гасим воркеров */
    /* SO_RCVTIMEO/SNDTIMEO на консоли срабатывают не всегда (особенно на паре uTP): будим recv/send сами */
    TLOCK(t);
    log_printf("bt stop: %d соединений закрываем", t->conn_n);
    for (int i = 0; i < t->conn_n; i++)
        if (t->conn_pe[i] && t->conn_pe[i]->sock >= 0) shutdown(t->conn_pe[i]->sock, SHUT_RDWR);
    SDL_UnlockMutex(t->lock);
    if (g.th) { SDL_WaitThread(g.th, NULL); free(g.peers); }
    for (int i = 0; i < WORKERS; i++)
        if (slot[i]) { SDL_WaitThread(slot[i]->thread, NULL); free(slot[i]->bits); free(slot[i]); }
    active_set(t, false);
    while (t->incoming > 0) SDL_Delay(50);   /* входящие воркеры держат указатель на t */
    log_printf("bt stop: соединения закрыты, дописываем очередь");
    TLOCK(t); t->wq_quit = true; SDL_CondBroadcast(t->wq_cv); SDL_UnlockMutex(t->lock);
    SDL_WaitThread(t->writer, NULL);   /* дописывает очередь и закрывает файлы */
    log_printf("bt stop: запись завершена");
    t->writer = NULL;
    t->stop = was_stop;
    t->speed = t->up_speed = 0;

    free(peers);
    log_printf("bt stop: peers освобождены");
    if (was_stop) t->state = BT_STOPPED;
    else if (all_done(t)) t->state = BT_DONE;
    else t->state = BT_ERROR;
    log_printf("bt stop: менеджер завершён, state %d", (int)t->state);
    return 0;
}

static SDL_SpinLock s_bt_init;

int bt_start(BtTorrent *t)
{
    if (t->manager) return 0;
    SDL_AtomicLock(&s_bt_init);
    if (!s_active_lock) s_active_lock = SDL_CreateMutex();
    if (!s_listening) {
        s_listening = true;
        utp_init(LISTEN_PORT, on_utp_accept);
        SDL_Thread *th = thread_big(listener, "bt-listen", NULL);
        if (th) SDL_DetachThread(th);
    }
    SDL_AtomicUnlock(&s_bt_init);
    t->stop = false;
    t->error[0] = 0;
    t->state = BT_IDLE;
    TLOCK(t);
    memset(t->inflight, 0, t->piece_count / 8 + 1);
    t->inflight_n = 0;
    SDL_UnlockMutex(t->lock);
    t->manager = thread_big(manager, "bt", t);
    return t->manager ? 0 : -1;
}

void bt_stop(BtTorrent *t)
{
    if (!t || !t->manager) return;
    t->stop = true;
    SDL_WaitThread(t->manager, NULL);
    t->manager = NULL;
}

bool bt_file_complete(BtTorrent *t, int i)
{
    if (i < 0 || i >= t->file_count) return false;
    BtFile *f = &t->files[i];
    if (!f->length) return true;
    uint32_t a = (uint32_t)(f->offset / t->piece_len), b = (uint32_t)((f->offset + f->length - 1) / t->piece_len);
    TLOCK(t);
    bool ok = true;
    for (uint32_t p = a; p <= b && ok; p++) ok = bit(t->have, p);
    SDL_UnlockMutex(t->lock);
    return ok;
}
