#pragma once
#include <stdbool.h>

typedef struct {
    char dev[16];        /* /dev/daN, N >= 1 */
    long long bytes;
    bool mounted;        /* уже смонтирован системой (FAT32/exFAT) */
} UsbDisk;

/* Внешние диски, которые видит ядро (внутренний /dev/da0 никогда не попадает в список). */
int usbdisk_list(UsbDisk *out, int max);

/* Стирает диск и делает на нём один раздел exFAT. expect_bytes — размер, показанный
   пользователю: если устройство за это время сменилось, форматирование не начнётся. */
int usbdisk_format(const char *dev, long long expect_bytes, void (*progress)(void *, int), void *pctx);
