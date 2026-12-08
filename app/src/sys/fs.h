#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>

/* Пути под /mnt/usbN открываются через окно GoldHEN — остальной код этого не замечает. */
void  fs_init(void);
FILE *fs_open(const char *path, const char *mode);
bool  fs_mkdir_p(const char *path);
bool  fs_remove(const char *path);            /* файл или пустой каталог */
bool  fs_write_file(const char *path, const void *data, size_t len);
char *fs_read_file(const char *path, size_t *out_len);
bool  fs_exists(const char *path);
long long fs_size(const char *path);          /* -1 — нет файла (stat() в этом тулчейне врёт про st_size) */
long long fs_free_bytes(const char *path);    /* свободно на ФС этого пути, -1 — неизвестно */

typedef struct { char path[16]; char fstype[16]; char from[88]; long long free_bytes; } FsUsb;
int   fs_usb_list(FsUsb *out, int max);       /* подключённые внешние диски */
/* Источник монтирования (внутри окна GoldHEN), \"\" — не смонтирован. */
void  fs_mount_from_raw(const char *mnt, char *from, int sz);
