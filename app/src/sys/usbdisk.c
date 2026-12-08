/* Поиск и подготовка внешних USB-дисков. Внутренний диск консоли — /dev/da0 (и da0xN);
   здесь он недостижим: имена проверяются строго по шаблону /dev/da[1-9], и каждый вызов
   форматирования перепроверяет имя и размер устройства прямо перед записью. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>

#include "sys/usbdisk.h"
#include "sys/exfat.h"
#include "sys/goldhen.h"
#include "sys/fs.h"
#include "sys/log.h"

#define DIOCGSECTORSIZE 0x40046480UL   /* _IOR('d', 128, u_int)  */
#define DIOCGMEDIASIZE  0x40086481UL   /* _IOR('d', 129, off_t)  */

static long bsd_ioctl(int fd, unsigned long cmd, void *arg)
{
    long ret, nr = 54;   /* ioctl напрямую: musl-обёртка может не знать FreeBSD-коды */
    long lfd = fd;
    unsigned char err;
    __asm__ volatile("syscall; setc %1"
                     : "=a"(ret), "=r"(err), "+D"(lfd), "+S"(cmd), "+d"(arg)
                     : "a"(nr)
                     : "rcx", "r8", "r9", "r10", "r11", "memory", "cc");
    return err ? -ret : ret;
}

/* Строго "/dev/daN", N = 1..9. Всё остальное, включая da0 и разделы, — отказ. */
static bool safe_name(const char *dev)
{
    return strlen(dev) == 8 && !strncmp(dev, "/dev/da", 7) && dev[7] >= '1' && dev[7] <= '9';
}

/* Размер в байтах, если сектор 512 и размер правдоподобен для флешки/внешнего диска. */
static long long disk_size(int fd)
{
    unsigned int sec = 0;
    long long size = 0;
    if (bsd_ioctl(fd, DIOCGSECTORSIZE, &sec) != 0 || sec != 512) return -1;
    if (bsd_ioctl(fd, DIOCGMEDIASIZE, &size) != 0) return -1;
    if (size < (64LL << 20) || size > (2LL << 40)) return -1;   /* 64 МБ .. 2 ТБ (предел MBR) */
    return size;
}

int usbdisk_list(UsbDisk *out, int max)
{
    /* какие daN уже смонтированы как /mnt/usbK — их не предлагаем, они и так рабочие */
    FsUsb mounted[8];
    int mn = fs_usb_list(mounted, 8);
    (void)mn;

    int n = 0;
    if (!gh_enter()) return 0;
    /* расширенное хранилище PS4 (/mnt/extN) — там игры пользователя; такие диски не трогаем */
    char ext[2][88];
    fs_mount_from_raw("/mnt/ext0", ext[0], sizeof ext[0]);
    fs_mount_from_raw("/mnt/ext1", ext[1], sizeof ext[1]);
    for (int i = 1; i <= 9 && n < max; i++) {
        char dev[16];
        snprintf(dev, sizeof dev, "/dev/da%d", i);
        if (!safe_name(dev)) continue;
        if (strstr(ext[0], dev + 5) || strstr(ext[1], dev + 5)) { log_printf("usbdisk: %s — расширенное хранилище, пропускаем", dev); continue; }
        int fd = open(dev, O_RDONLY);
        if (fd < 0) continue;
        long long size = disk_size(fd);
        close(fd);
        if (size < 0) continue;
        bool busy = false;
        for (int k = 0; k < mn; k++) if (strstr(mounted[k].from, dev + 5)) busy = true;
        snprintf(out[n].dev, sizeof out[n].dev, "%s", dev);
        out[n].bytes = size;
        out[n].mounted = busy;
        n++;
    }
    gh_leave();
    return n;
}

typedef struct { int fd; } Dev;

static int dev_write(void *ctx, uint64_t sector, const void *buf, uint32_t n)
{
    Dev *d = ctx;
    const char *p = buf;
    uint64_t off = sector * 512;
    while (n) {
        uint32_t chunk = n > 256 ? 256 : n;   /* по 128 КБ — как привык драйвер */
        ssize_t w = pwrite(d->fd, p, (size_t)chunk * 512, (off_t)off);
        if (w != (ssize_t)chunk * 512) return -1;
        p += (size_t)chunk * 512;
        off += (uint64_t)chunk * 512;
        n -= chunk;
    }
    return 0;
}

int usbdisk_format(const char *dev, long long expect_bytes, void (*progress)(void *, int), void *pctx)
{
    if (!safe_name(dev)) { log_printf("usbdisk: отказ, имя %s", dev); return -10; }
    if (!gh_enter()) return -11;
    int fd = open(dev, O_RDWR);
    gh_leave();
    if (fd < 0) { log_printf("usbdisk: %s не открылся", dev); return -12; }

    /* устройство могли заменить между выбором и подтверждением — сверяем размер */
    long long size = disk_size(fd);
    if (size < 0 || size != expect_bytes) {
        log_printf("usbdisk: %s размер %lld, ожидали %lld — отказ", dev, size, expect_bytes);
        close(fd);
        return -13;
    }
    log_printf("usbdisk: форматирую %s (%lld байт) в exFAT", dev, size);
    Dev d = { fd };
    int rc = exfat_format((uint64_t)size / 512, "PS4HUB", (uint32_t)rand(), dev_write, &d, progress, pctx);
    fsync(fd);
    close(fd);
    log_printf("usbdisk: %s готово rc=%d", dev, rc);
    return rc;
}
