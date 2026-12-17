#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <errno.h>

#include "sys/fs.h"
#include "sys/log.h"
#include "sys/goldhen.h"
#include "app.h"

/* Внешние диски (/mnt/usbN) из песочницы не видны: открываем их в коротком окне GoldHEN.
   Открытый дескриптор остаётся рабочим и после выхода из окна. */
static bool needs_root(const char *path) { return !strncmp(path, "/mnt/usb", 8); }

static void copy_asset(const char *name)
{
    char dst[128], src[128];
    snprintf(dst, sizeof dst, HUB_ROOT "/%s", name);
    snprintf(src, sizeof src, "/app0/assets/%s", name);
    size_t n = 0, m = 0;
    char *d = fs_read_file(src, &n);
    if (!d) return;
    char *old = fs_read_file(dst, &m);
    if (!old || m != n || memcmp(old, d, n)) fs_write_file(dst, d, n);
    free(old);
    free(d);
}

void fs_init(void)
{
    fs_mkdir_p(HUB_ROOT);
    fs_mkdir_p(HUB_DOWNLOADS);
    fs_mkdir_p(HUB_CACHE);
    /* /app0 пропадает, пока процесс в окне GoldHEN, — держим нужное из assets в /data */
    copy_asset("cacert.pem");
    copy_asset("rpi.bin");
    copy_asset("genres.tsv");
}

FILE *fs_open(const char *path, const char *mode)
{
    if (!needs_root(path)) return fopen(path, mode);
    if (!gh_enter()) return NULL;
    FILE *f = fopen(path, mode);
    gh_leave();
    return f;
}

static bool mkdir_p(const char *path)
{
    char tmp[512];
    snprintf(tmp, sizeof tmp, "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        mkdir(tmp, 0777);
        *p = '/';
    }
    return mkdir(tmp, 0777) == 0 || errno == EEXIST;
}

bool fs_mkdir_p(const char *path)
{
    if (!needs_root(path)) return mkdir_p(path);
    if (!gh_enter()) return false;
    bool ok = mkdir_p(path);
    gh_leave();
    return ok;
}

bool fs_remove(const char *path)
{
    bool root = needs_root(path);
    if (root && !gh_enter()) return false;
    bool ok = unlink(path) == 0 || rmdir(path) == 0;
    if (root) gh_leave();
    return ok;
}

bool fs_write_file(const char *path, const void *data, size_t len)
{
    FILE *f = fs_open(path, "wb");
    if (!f) return false;
    bool ok = fwrite(data, 1, len, f) == len;
    fclose(f);
    return ok;
}

char *fs_read_file(const char *path, size_t *out_len)
{
    FILE *f = fs_open(path, "rb");
    if (!f) return NULL;
    fseeko(f, 0, SEEK_END);
    long long sz = (long long)ftello(f);
    fseeko(f, 0, SEEK_SET);
    if (sz < 0) { fclose(f); return NULL; }
    char *buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) { free(buf); fclose(f); return NULL; }
    buf[sz] = 0;
    fclose(f);
    if (out_len) *out_len = (size_t)sz;
    return buf;
}

/* Не через stat(): в struct stat тулчейна mode_t 4 байта, а у ядра PS4 (FreeBSD 9) — 2,
   и st_size читается со сдвигом (там оказывается st_blocks). */
long long fs_size(const char *path)
{
    FILE *f = fs_open(path, "rb");
    if (!f) return -1;
    fseeko(f, 0, SEEK_END);
    long long n = (long long)ftello(f);
    fclose(f);
    return n;
}

bool fs_exists(const char *path) { return fs_size(path) >= 0; }

/* statfs musl ждёт Linux-структуру, а ядро — FreeBSD 9: зовём syscall 396 напрямую
   и читаем поля по смещениям struct statfs FreeBSD 9 (472 байта). */
static int bsd_statfs(const char *path, uint64_t *buf)
{
    long ret, nr = 396;
    unsigned char err;
    __asm__ volatile("syscall; setc %1"
                     : "=a"(ret), "=r"(err), "+D"(path), "+S"(buf)
                     : "a"(nr)
                     : "rcx", "rdx", "r8", "r9", "r10", "r11", "memory", "cc");
    return err ? (int)ret : 0;
}

static long long free_at(const char *p, char *fstype, char *mnton, char *from)
{
    uint64_t buf[64] = { 0 };
    if (bsd_statfs(p, buf)) return -1;
    uint64_t bsize = buf[2];          /* f_bsize  @16 */
    int64_t bavail = (int64_t)buf[6]; /* f_bavail @48 */
    if (fstype) snprintf(fstype, 16, "%s", (const char *)buf + 280);   /* f_fstypename */
    if (mnton) snprintf(mnton, 88, "%s", (const char *)buf + 384);     /* f_mntonname  */
    if (from) snprintf(from, 88, "%s", (const char *)buf + 296);       /* f_mntfromname */
    if (!bsize || bsize > (1u << 20) || bavail < 0) return -1;
    static bool logged;   /* сырые поля — чтобы сверять с «Настройки → Память» по логам */
    if (!logged && !fstype) {
        logged = true;
        log_printf("statfs %s: bsize %llu blocks %llu bfree %llu bavail %lld", p,
                   (unsigned long long)bsize, (unsigned long long)buf[4], (unsigned long long)buf[5], (long long)bavail);
    }
    return (long long)((uint64_t)bavail * bsize);
}

/* Свободно на ФС, где лежит path. Внутренняя память — это /user (из песочницы statfs запрещён). */
long long fs_free_bytes(const char *path)
{
    long long b = needs_root(path) ? -1 : free_at(path, NULL, NULL, NULL);
    if (b >= 0) return b;
    if (!gh_enter()) return -1;
    b = free_at(needs_root(path) ? path : "/user", NULL, NULL, NULL);
    gh_leave();
    return b;
}

int fs_usb_list(FsUsb *out, int max)
{
    int n = 0;
    if (!gh_enter()) return 0;
    for (int i = 0; i < 8 && n < max; i++) {
        char p[16], type[16] = "", mnt[88] = "", from[88] = "";
        snprintf(p, sizeof p, "/mnt/usb%d", i);
        long long b = free_at(p, type, mnt, from);
        if (b < 0 || strcmp(mnt, p)) continue;   /* не смонтирован: statfs отдаёт родительскую ФС */
        snprintf(out[n].path, sizeof out[n].path, "%s", p);
        snprintf(out[n].fstype, sizeof out[n].fstype, "%s", type);
        snprintf(out[n].from, sizeof out[n].from, "%s", from);
        out[n].free_bytes = b;
        n++;
    }
    gh_leave();
    return n;
}

/* С какого устройства смонтирован mnt ("" — не смонтирован). Вызывать внутри окна GoldHEN. */
void fs_mount_from_raw(const char *mnt, char *from, int sz)
{
    char on[88] = "", fr[88] = "";
    from[0] = 0;
    if (free_at(mnt, NULL, on, fr) >= 0 && !strcmp(on, mnt)) snprintf(from, (size_t)sz, "%s", fr);
}
