#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>
#include <SDL.h>

#include <smb2/smb2.h>
#include <smb2/libsmb2.h>
#include <nfsc/libnfs.h>

#include "sys/vfs.h"
#include "sys/fs.h"
#include "sys/goldhen.h"
#include "sys/config.h"
#include "sys/log.h"

int sceKernelGetdents(int fd, char *buf, int nbytes);

#define CHUNK (1 << 20)
#define E(...) do { if (err) snprintf(err, (size_t)errsz, __VA_ARGS__); } while (0)

/* ---------- пути ---------- */

bool vfs_is_net(const char *p) { return !strncmp(p, "net", 3) && p[3] >= '0' && p[3] < '0' + NET_MAX && p[4] == ':'; }
static int net_idx(const char *p) { return p[3] - '0'; }
static const char *net_rel(const char *p) { return p[5] ? p + 5 : "/"; }   /* "/папка/файл" */
static bool usb(const char *p) { return !strncmp(p, "/mnt/usb", 8); }

const char *vfs_basename(const char *p)
{
    const char *s = strrchr(p, '/');
    return s && s[1] ? s + 1 : p;
}

void vfs_parent(const char *p, char *out, int sz)
{
    snprintf(out, (size_t)sz, "%s", p);
    char *s = strrchr(out, '/');
    if (!s) return;
    if (vfs_is_net(out) && s == out + 5) s[1] = 0;   /* корень сетевого хранилища — "netN:/" */
    else if (s == out) s[1] = 0;
    else *s = 0;
}

void vfs_join(const char *dir, const char *name, char *out, int sz)
{
    size_t n = strlen(dir);
    snprintf(out, (size_t)sz, "%s%s%s", dir, n && dir[n - 1] == '/' ? "" : "/", name);
}

/* ---------- сетевые подключения: одно на хранилище, под мьютексом (libsmb2/libnfs не потокобезопасны) ---------- */

typedef struct {
    SDL_mutex *m;
    struct smb2_context *smb;
    struct nfs_context *nfs;
    char dir[128];        /* SMB: подпапка внутри шары */
    int files;            /* открытых файлов — пока они есть, подключение не пересоздаём */
} Net;
static Net s_net[NET_MAX];
static SDL_SpinLock s_init;

static Net *net_lock(int i)
{
    SDL_AtomicLock(&s_init);
    if (!s_net[i].m) s_net[i].m = SDL_CreateMutex();
    SDL_AtomicUnlock(&s_init);
    SDL_LockMutex(s_net[i].m);
    return &s_net[i];
}
static void net_unlock(Net *n) { SDL_UnlockMutex(n->m); }

static void net_drop(Net *n)
{
    if (n->smb) { smb2_disconnect_share(n->smb); smb2_destroy_context(n->smb); }
    if (n->nfs) nfs_destroy_context(n->nfs);
    n->smb = NULL; n->nfs = NULL; n->dir[0] = 0;
}

/* Английские ошибки libsmb2/libnfs → что случилось и что поправить. Неизвестное — как есть. */
static const char *net_ru(const char *raw)
{
    static const struct { const char *key, *ru; } M[] = {
        { "LOGON_FAILURE",         "неверное имя пользователя или пароль — проверьте их в настройках хранилища" },
        { "ACCOUNT_DISABLED",      "учётная запись на сервере отключена — для гостевого входа включите гостевой доступ" },
        { "BAD_NETWORK_NAME",      "такой общей папки на сервере нет — проверьте «Путь»" },
        { "ACCESS_DENIED",         "сервер не пускает в папку — проверьте права на общую папку или включите гостевой доступ" },
        { "DISK_FULL",             "на сервере закончилось место" },
        { "SHARING_VIOLATION",     "файл занят другой программой на сервере" },
        { "OBJECT_NAME_COLLISION", "файл с таким именем уже есть" },
        { "OBJECT_NAME_NOT_FOUND", "файл не найден" },
        { "OBJECT_PATH_NOT_FOUND", "папка не найдена — проверьте «Путь»" },
        { "ERR_ACCES",             "сервер не разрешает доступ этой консоли — добавьте её адрес в настройки экспорта NFS" },
        { "ERR_NOENT",             "такой папки или экспорта нет — проверьте «Путь»" },
        { "ERR_NOSPC",             "на сервере закончилось место" },
        { "ERR_ROFS",              "папка на сервере только для чтения" },
        { "refused",               "сервер отказал в подключении — включён ли на нём общий доступ (SMB/NFS)?" },
        { "imed out",              "сервер не отвечает — включён ли компьютер или NAS и верный ли адрес" },
        { "Timeout",               "сервер не отвечает — включён ли компьютер или NAS и верный ли адрес" },
        { "connect",               "не удалось подключиться — включён ли компьютер или NAS и верный ли адрес" },
    };
    if (!raw) return "нет подключения";
    for (size_t i = 0; i < sizeof M / sizeof M[0]; i++) if (strstr(raw, M[i].key)) return M[i].ru;
    return raw;
}

static const char *net_err(Net *n) { return net_ru(n->smb ? smb2_get_error(n->smb) : n->nfs ? nfs_get_error(n->nfs) : NULL); }

/* Подключиться, если ещё нет. Вызывать под net_lock. */
static bool net_up(Net *n, int i, char *err, int errsz)
{
    if (n->smb || n->nfs) return true;
    const NetStore *c = &g_cfg.net[i];
    if (!c->type || !c->host[0] || !c->path[0]) { E("Хранилище не настроено"); return false; }
    if (c->type == 1) {
        const char *p = c->path;
        while (*p == '/' || *p == '\\') p++;
        char share[128];
        snprintf(share, sizeof share, "%s", p);
        char *slash = strpbrk(share, "/\\");
        if (slash) { *slash = 0; snprintf(n->dir, sizeof n->dir, "%s", slash + 1); }
        n->smb = smb2_init_context();
        if (!n->smb) { E("Нет памяти"); return false; }
        smb2_set_timeout(n->smb, 20);
        smb2_set_security_mode(n->smb, SMB2_NEGOTIATE_SIGNING_ENABLED);
        const char *user = c->user[0] ? c->user : "guest";
        smb2_set_user(n->smb, user);
        smb2_set_password(n->smb, c->pass);
        log_printf("vfs: smb подключаюсь к %s, шара '%s'", c->host, share);
        if (smb2_connect_share(n->smb, c->host, share, user) < 0) {
            E("SMB: %s", net_ru(smb2_get_error(n->smb)));
            log_printf("vfs: smb %s/%s: %s", c->host, share, smb2_get_error(n->smb));
            net_drop(n);
            return false;
        }
        return true;
    }
    n->nfs = nfs_init_context();
    if (!n->nfs) { E("Нет памяти"); return false; }
    nfs_set_timeout(n->nfs, 20000);
    log_printf("vfs: nfs монтирую %s:%s", c->host, c->path);
    if (nfs_mount(n->nfs, c->host, c->path) < 0) {
        E("NFS: %s", net_ru(nfs_get_error(n->nfs)));
        log_printf("vfs: nfs %s:%s: %s", c->host, c->path, nfs_get_error(n->nfs));
        net_drop(n);
        return false;
    }
    return true;
}

/* Путь внутри подключения. */
static void net_path(const Net *n, const char *rel, char *out, int sz)
{
    while (*rel == '/') rel++;
    if (n->smb) snprintf(out, (size_t)sz, "%s%s%s", n->dir, n->dir[0] && rel[0] ? "/" : "", rel);
    else snprintf(out, (size_t)sz, "/%s", rel);
}

/* Сетевая операция: подключиться, выполнить; при ошибке один раз переподключиться и повторить. */
#define NET_OP(path, body) do { \
    int i_ = net_idx(path); Net *n = net_lock(i_); bool ok = false; \
    for (int try_ = 0; try_ < 2 && !ok; try_++) { \
        if (try_ && n->files) break; \
        if (try_) net_drop(n); \
        if (!net_up(n, i_, err, errsz)) break; \
        char np[384]; net_path(n, net_rel(path), np, sizeof np); \
        body \
    } \
    net_unlock(n); return ok; } while (0)

void vfs_net_reset(int i)
{
    Net *n = net_lock(i);
    if (!n->files) net_drop(n);
    net_unlock(n);
}

/* ---------- список ---------- */

static int cmp_ent(const void *a, const void *b)
{
    const VfsEnt *x = a, *y = b;
    if (x->dir != y->dir) return x->dir ? -1 : 1;
    return strcasecmp(x->name, y->name);
}

static bool add_ent(VfsEnt *out, int max, int *cnt, const char *name, bool dir, long long size)
{
    if (!strcmp(name, ".") || !strcmp(name, "..") || *cnt >= max) return false;
    VfsEnt *e = &out[(*cnt)++];
    snprintf(e->name, sizeof e->name, "%s", name);
    e->dir = dir;
    e->size = dir ? -1 : size;
    return true;
}

/* Каталог через getdents: struct dirent у ядра FreeBSD, а не у musl. */
static int local_list(const char *dir, VfsEnt *out, int max, char *err, int errsz)
{
    bool root = usb(dir);
    if (root && !gh_enter()) { E("Нет доступа к USB"); return -1; }
    int fd = open(dir, O_RDONLY), cnt = 0;
    if (fd < 0) { if (root) gh_leave(); E("Папка не открывается"); return -1; }
    char *buf = malloc(16384);
    int r;
    while (buf && (r = sceKernelGetdents(fd, buf, 16384)) > 0) {
        for (int off = 0; off < r; ) {
            uint16_t reclen; uint8_t type, namlen;
            memcpy(&reclen, buf + off + 4, 2);
            type = (uint8_t)buf[off + 6]; namlen = (uint8_t)buf[off + 7];
            if (!reclen) break;
            char name[256];
            memcpy(name, buf + off + 8, namlen); name[namlen] = 0;
            bool isdir = type == 4;   /* DT_DIR */
            long long size = -1;
            if (!isdir && strcmp(name, ".") && strcmp(name, "..")) {
                char full[512];
                vfs_join(dir, name, full, sizeof full);
                FILE *f = fopen(full, "rb");   /* размер — не через stat(): см. fs_size() */
                if (f) { fseeko(f, 0, SEEK_END); size = (long long)ftello(f); fclose(f); }
            }
            add_ent(out, max, &cnt, name, isdir, size);
            off += reclen;
        }
    }
    free(buf);
    close(fd);
    if (root) gh_leave();
    return cnt;
}

static int net_list(const char *dir, VfsEnt *out, int max, char *err, int errsz)
{
    int i = net_idx(dir), cnt = -1;
    Net *n = net_lock(i);
    for (int t = 0; t < 2 && cnt < 0; t++) {
        if (t && n->files) break;
        if (t) net_drop(n);
        if (!net_up(n, i, err, errsz)) break;
        char np[384];
        net_path(n, net_rel(dir), np, sizeof np);
        if (n->smb) {
            struct smb2dir *d = smb2_opendir(n->smb, np);
            if (!d) { E("%s", net_ru(smb2_get_error(n->smb))); continue; }
            cnt = 0;
            for (struct smb2dirent *e; (e = smb2_readdir(n->smb, d)); )
                add_ent(out, max, &cnt, e->name, e->st.smb2_type == SMB2_TYPE_DIRECTORY, (long long)e->st.smb2_size);
            smb2_closedir(n->smb, d);
        } else {
            struct nfsdir *d = NULL;
            if (nfs_opendir(n->nfs, np, &d) < 0) { E("%s", net_ru(nfs_get_error(n->nfs))); continue; }
            cnt = 0;
            for (struct nfsdirent *e; (e = nfs_readdir(n->nfs, d)); )
                add_ent(out, max, &cnt, e->name, e->type == 2 /* NF3DIR */, (long long)e->size);
            nfs_closedir(n->nfs, d);
        }
    }
    net_unlock(n);
    return cnt;
}

int vfs_list(const char *dir, VfsEnt *out, int max, char *err, int errsz)
{
    int n = vfs_is_net(dir) ? net_list(dir, out, max, err, errsz) : local_list(dir, out, max, err, errsz);
    if (n > 0) qsort(out, (size_t)n, sizeof *out, cmp_ent);
    return n;
}

/* ---------- операции ---------- */

bool vfs_mkdir(const char *path, char *err, int errsz)
{
    if (!vfs_is_net(path)) {
        if (fs_mkdir_p(path)) return true;
        E("Папка не создалась");
        return false;
    }
    NET_OP(path, {
        ok = n->smb ? smb2_mkdir(n->smb, np) >= 0 : nfs_mkdir(n->nfs, np) >= 0;
        if (!ok) E("%s", net_err(n));
    });
}

static bool remove_one(const char *path, bool dir, char *err, int errsz)
{
    if (!vfs_is_net(path)) {
        if (fs_remove(path)) return true;
        E("Не удалось удалить %s", vfs_basename(path));
        return false;
    }
    NET_OP(path, {
        ok = n->smb ? (dir ? smb2_rmdir(n->smb, np) : smb2_unlink(n->smb, np)) >= 0
                    : (dir ? nfs_rmdir(n->nfs, np) : nfs_unlink(n->nfs, np)) >= 0;
        if (!ok) E("%s", net_err(n));
    });
}

bool vfs_remove_one(const char *path)
{
    return remove_one(path, false, NULL, 0) || remove_one(path, true, NULL, 0);
}

bool vfs_remove(const char *path, char *err, int errsz)
{
    if (!vfs_is_dir(path)) return remove_one(path, false, err, errsz);
    VfsEnt *e = malloc(sizeof *e * 1024);
    if (!e) { E("Нет памяти"); return false; }
    int cnt = vfs_list(path, e, 1024, err, errsz);
    bool ok = cnt >= 0;
    for (int i = 0; ok && i < cnt; i++) {
        char sub[512];
        vfs_join(path, e[i].name, sub, sizeof sub);
        ok = e[i].dir ? vfs_remove(sub, err, errsz) : remove_one(sub, false, err, errsz);
    }
    free(e);
    return ok && remove_one(path, true, err, errsz);
}

bool vfs_rename(const char *from, const char *to, char *err, int errsz)
{
    if (vfs_is_net(from) != vfs_is_net(to) || (vfs_is_net(from) && net_idx(from) != net_idx(to))) { E("Только внутри одного хранилища"); return false; }
    if (!vfs_is_net(from)) {
        bool root = usb(from) || usb(to);
        if (root && !gh_enter()) { E("Нет доступа к USB"); return false; }
        bool ok = rename(from, to) == 0;
        if (root) gh_leave();
        if (!ok) E("Не удалось переименовать");
        return ok;
    }
    NET_OP(from, {
        char np2[384];
        net_path(n, net_rel(to), np2, sizeof np2);
        ok = n->smb ? smb2_rename(n->smb, np, np2) >= 0 : nfs_rename(n->nfs, np, np2) >= 0;
        if (!ok) E("%s", net_err(n));
    });
}

static bool net_stat(const char *path, long long *size, bool *dir)
{
    char *err = NULL; int errsz = 0;
    NET_OP(path, {
        if (n->smb) {
            struct smb2_stat_64 st;
            ok = smb2_stat(n->smb, np, &st) >= 0;
            if (ok) { *size = (long long)st.smb2_size; *dir = st.smb2_type == SMB2_TYPE_DIRECTORY; }
        } else {
            struct nfs_stat_64 st;
            ok = nfs_stat64(n->nfs, np, &st) >= 0;
            if (ok) { *size = (long long)st.nfs_size; *dir = (st.nfs_mode & 0170000) == 0040000; }
        }
        if (!ok) break;   /* «нет файла» — не повод переподключаться */
    });
}

long long vfs_size(const char *path)
{
    if (!vfs_is_net(path)) return fs_size(path);
    long long sz = -1; bool dir = false;
    return net_stat(path, &sz, &dir) && !dir ? sz : -1;
}

bool vfs_is_dir(const char *path)
{
    if (vfs_is_net(path)) {
        long long sz; bool dir = false;
        return net_stat(path, &sz, &dir) && dir;
    }
    bool root = usb(path);
    if (root && !gh_enter()) return false;
    int fd = open(path, O_RDONLY);
    char buf[1024];
    bool dir = fd >= 0 && sceKernelGetdents(fd, buf, sizeof buf) >= 0;   /* у файла getdents — ошибка */
    if (fd >= 0) close(fd);
    if (root) gh_leave();
    return dir;
}

long long vfs_free(const char *path)
{
    if (!vfs_is_net(path)) return fs_free_bytes(path);
    long long b = -1;
    int i = net_idx(path);
    Net *n = net_lock(i);
    if (net_up(n, i, NULL, 0)) {
        char np[384];
        net_path(n, net_rel(path), np, sizeof np);
        if (n->smb) { struct smb2_statvfs v; if (smb2_statvfs(n->smb, np, &v) >= 0) b = (long long)(v.f_bavail * v.f_bsize); }
        else { struct nfs_statvfs_64 v; if (nfs_statvfs64(n->nfs, np, &v) >= 0) b = (long long)(v.f_bavail * v.f_frsize); }
    }
    net_unlock(n);
    return b;
}

/* ---------- файлы ---------- */

struct VfsFile {
    FILE *fp;
    int net;                /* -1 — локальный */
    struct smb2fh *sf;
    struct nfsfh *nf;
    long long size;
    char path[384];
};

VfsFile *vfs_open(const char *path, int mode, char *err, int errsz)
{
    bool write = mode == VFS_WRITE, upd = mode == VFS_UPDATE;
    VfsFile *f = calloc(1, sizeof *f);
    if (!f) { E("Нет памяти"); return NULL; }
    f->net = -1;
    if (!vfs_is_net(path)) {
        f->fp = fs_open(path, write ? "wb" : upd ? "r+b" : "rb");
        if (!f->fp && upd) f->fp = fs_open(path, "w+b");
        if (!f->fp) { E("Не открыть %s", vfs_basename(path)); free(f); return NULL; }
        if (!write) { fseeko(f->fp, 0, SEEK_END); f->size = (long long)ftello(f->fp); }
        return f;
    }
    int i = net_idx(path);
    Net *n = net_lock(i);
    for (int t = 0; t < 2 && !f->sf && !f->nf; t++) {
        if (t && n->files) break;
        if (t) net_drop(n);
        if (!net_up(n, i, err, errsz)) break;
        net_path(n, net_rel(path), f->path, sizeof f->path);
        if (n->smb) {
            f->sf = smb2_open(n->smb, f->path, write ? O_WRONLY | O_CREAT | O_TRUNC : upd ? O_RDWR | O_CREAT : O_RDONLY);
            /* скрытый файл (имя с точки) SMB не даёт перезаписать (ACCESS_DENIED) — открываем и обрезаем сами */
            if (!f->sf && write && (f->sf = smb2_open(n->smb, f->path, O_WRONLY)) && smb2_ftruncate(n->smb, f->sf, 0) < 0) {
                smb2_close(n->smb, f->sf);
                f->sf = NULL;
            }
            struct smb2_stat_64 st;
            if (f->sf && !write && smb2_fstat(n->smb, f->sf, &st) >= 0) f->size = (long long)st.smb2_size;
        } else {
            int rc = write ? nfs_creat(n->nfs, f->path, 0644, &f->nf)
                           : upd ? nfs_open2(n->nfs, f->path, O_RDWR | O_CREAT, 0644, &f->nf)
                                 : nfs_open(n->nfs, f->path, O_RDONLY, &f->nf);
            if (rc < 0) f->nf = NULL;
            struct nfs_stat_64 st;
            if (f->nf && !write && nfs_stat64(n->nfs, f->path, &st) >= 0) f->size = (long long)st.nfs_size;
        }
        if (!f->sf && !f->nf && err) E("Не открыть %s: %s", vfs_basename(path), net_err(n));
    }
    if (!f->sf && !f->nf) { net_unlock(n); free(f); return NULL; }
    f->net = i;
    n->files++;
    net_unlock(n);
    return f;
}

long long vfs_fsize(VfsFile *f) { return f->size; }

int vfs_pread(VfsFile *f, void *buf, int len, long long off)
{
    if (f->net < 0) {
        if (fseeko(f->fp, (off_t)off, SEEK_SET)) return -1;
        return (int)fread(buf, 1, (size_t)len, f->fp);
    }
    Net *n = net_lock(f->net);
    int got = 0;
    while (got < len) {   /* сервер отдаёт не больше своего max read size за раз */
        int r = n->smb ? smb2_pread(n->smb, f->sf, (uint8_t *)buf + got, (uint32_t)(len - got), (uint64_t)(off + got))
                       : nfs_pread(n->nfs, f->nf, (char *)buf + got, (size_t)(len - got), (uint64_t)(off + got));
        if (r < 0) { if (!got) got = -1; break; }
        if (r == 0) break;
        got += r;
    }
    net_unlock(n);
    return got;
}

int vfs_pwrite(VfsFile *f, const void *buf, int len, long long off)
{
    if (f->net < 0) {
        if (fseeko(f->fp, (off_t)off, SEEK_SET)) return -1;
        /* fflush сразу: тот же файл параллельно читает другой дескриптор (отдача в торренте) */
        return fwrite(buf, 1, (size_t)len, f->fp) == (size_t)len && !fflush(f->fp) ? len : -1;
    }
    Net *n = net_lock(f->net);
    int put = 0;
    while (put < len) {
        int w = n->smb ? smb2_pwrite(n->smb, f->sf, (const uint8_t *)buf + put, (uint32_t)(len - put), (uint64_t)(off + put))
                       : nfs_pwrite(n->nfs, f->nf, (const char *)buf + put, (size_t)(len - put), (uint64_t)(off + put));
        if (w <= 0) { put = -1; break; }
        put += w;
    }
    net_unlock(n);
    return put;
}

void vfs_close(VfsFile *f)
{
    if (!f) return;
    if (f->net < 0) fclose(f->fp);
    else {
        Net *n = net_lock(f->net);
        if (n->smb) smb2_close(n->smb, f->sf);
        else nfs_close(n->nfs, f->nf);
        n->files--;
        net_unlock(n);
    }
    free(f);
}

/* ---------- копирование ---------- */

typedef struct {
    void (*progress)(void *, long long, long long);
    void *ctx;
    volatile bool *stop;
    long long done, total;
    unsigned char *buf;
} Copy;

static long long tree_size(const char *path)
{
    if (!vfs_is_dir(path)) { long long s = vfs_size(path); return s > 0 ? s : 0; }
    VfsEnt *e = malloc(sizeof *e * 1024);
    if (!e) return 0;
    int cnt = vfs_list(path, e, 1024, NULL, 0);
    long long sum = 0;
    for (int i = 0; i < cnt; i++) {
        char sub[512];
        vfs_join(path, e[i].name, sub, sizeof sub);
        sum += e[i].dir ? tree_size(sub) : (e[i].size > 0 ? e[i].size : 0);
    }
    free(e);
    return sum;
}

static bool copy_file(Copy *c, const char *from, const char *to, char *err, int errsz)
{
    VfsFile *in = vfs_open(from, VFS_READ, err, errsz);
    if (!in) return false;
    VfsFile *out = vfs_open(to, VFS_WRITE, err, errsz);
    if (!out) { vfs_close(in); return false; }
    bool ok = true;
    for (long long off = 0; ok && off < in->size; ) {
        if (c->stop && *c->stop) { E("Прервано"); ok = false; break; }
        int want = in->size - off < CHUNK ? (int)(in->size - off) : CHUNK;
        int r = vfs_pread(in, c->buf, want, off);
        if (r <= 0) { E("Ошибка чтения %s", vfs_basename(from)); ok = false; break; }
        if (vfs_pwrite(out, c->buf, r, off) != r) { E("Ошибка записи %s", vfs_basename(to)); ok = false; break; }
        off += r;
        c->done += r;
        if (c->progress) c->progress(c->ctx, c->done, c->total);
    }
    vfs_close(in);
    vfs_close(out);
    if (!ok) remove_one(to, false, NULL, 0);   /* не оставлять обрубок */
    return ok;
}

static bool copy_tree(Copy *c, const char *from, const char *to, char *err, int errsz)
{
    if (!vfs_is_dir(from)) return copy_file(c, from, to, err, errsz);
    if (!vfs_mkdir(to, err, errsz) && !vfs_is_dir(to)) return false;
    VfsEnt *e = malloc(sizeof *e * 1024);
    if (!e) { E("Нет памяти"); return false; }
    int cnt = vfs_list(from, e, 1024, err, errsz);
    bool ok = cnt >= 0;
    for (int i = 0; ok && i < cnt; i++) {
        char a[512], b[512];
        vfs_join(from, e[i].name, a, sizeof a);
        vfs_join(to, e[i].name, b, sizeof b);
        ok = copy_tree(c, a, b, err, errsz);
    }
    free(e);
    return ok;
}

bool vfs_copy(const char *from, const char *to, void (*progress)(void *, long long, long long), void *ctx,
              volatile bool *stop, char *err, int errsz)
{
    size_t fl = strlen(from);
    bool slash_end = fl > 0 && from[fl - 1] == '/';
    if (!strncmp(to, from, fl) && (slash_end || to[fl] == '/' || !to[fl])) { E("Нельзя копировать папку в саму себя"); return false; }
    Copy c = { progress, ctx, stop, 0, tree_size(from), malloc(CHUNK) };
    if (!c.buf) { E("Нет памяти"); return false; }
    log_printf("vfs: копирую %s -> %s (%lld МБ)", from, to, c.total >> 20);
    bool ok = copy_tree(&c, from, to, err, errsz);
    log_printf("vfs: копирование %s", ok ? "готово" : err ? err : "ошибка");
    free(c.buf);
    return ok;
}

/* ---------- корни и проверка ---------- */

void vfs_store_label(const char *path, char *out, int sz)
{
    if (vfs_is_net(path)) {
        const NetStore *c = &g_cfg.net[net_idx(path)];
        snprintf(out, (size_t)sz, "%s %s · %s", c->type == 2 ? "NFS" : "SMB", c->host, c->path);
    } else if (usb(path)) snprintf(out, (size_t)sz, "USB %c", path[8] ? path[8] + 1 : '1');
    else snprintf(out, (size_t)sz, "Память консоли");
}

int vfs_roots(VfsRoot *out, int max)
{
    int n = 0;
    if (n < max) { snprintf(out[n].path, sizeof out[n].path, "/data"); snprintf(out[n].label, sizeof out[n].label, "Память консоли"); out[n++].net = false; }
    FsUsb u[8];
    int un = fs_usb_list(u, 8);
    for (int i = 0; i < un && n < max; i++) {
        snprintf(out[n].path, sizeof out[n].path, "%s", u[i].path);
        snprintf(out[n].label, sizeof out[n].label, "USB %c · %s", u[i].path[8] + 1, u[i].fstype);
        out[n++].net = false;
    }
    for (int i = 0; i < NET_MAX && n < max; i++) {
        if (!g_cfg.net[i].type) continue;
        snprintf(out[n].path, sizeof out[n].path, "net%d:/", i);
        vfs_store_label(out[n].path, out[n].label, sizeof out[n].label);
        out[n++].net = true;
    }
    return n;
}

bool vfs_net_test(int i, char *err, int errsz)
{
    vfs_net_reset(i);   /* настройки могли поменяться */
    char p[32];
    snprintf(p, sizeof p, "net%d:/.pandahub-test", i);
    VfsFile *f = vfs_open(p, VFS_WRITE, err, errsz);
    if (!f) return false;
    bool ok = vfs_pwrite(f, "ok\n", 3, 0) == 3;
    vfs_close(f);
    if (!ok) E("Запись не прошла");
    remove_one(p, false, NULL, 0);
    log_printf("vfs: проверка net%d %s", i, ok ? "ок" : (err ? err : "ошибка"));
    return ok;
}
