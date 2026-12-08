#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Единый доступ к хранилищам. Путь — либо обычный ("/data/…", "/mnt/usbN/…"),
 * либо сетевой "netN:/папка/файл" (N — g_cfg.net[N], SMB или NFS).
 * Сетевые вызовы блокирующие — только из фоновых потоков. Ошибки — текстом в err. */

typedef struct { char name[128]; bool dir; long long size; } VfsEnt;
typedef struct VfsFile VfsFile;

/* Корни хранилищ для «Файлов»: путь и подпись. */
typedef struct { char path[24]; char label[96]; bool net; } VfsRoot;
int  vfs_roots(VfsRoot *out, int max);

bool vfs_is_net(const char *path);
/* Подпись хранилища, где лежит path («Память консоли», «USB 1», «SMB 192.168.1.1 · games»). */
void vfs_store_label(const char *path, char *out, int sz);

int  vfs_list(const char *dir, VfsEnt *out, int max, char *err, int errsz);   /* -1 — ошибка; папки первыми */
bool vfs_mkdir(const char *path, char *err, int errsz);
bool vfs_remove(const char *path, char *err, int errsz);                       /* файл или папка со всем содержимым */
bool vfs_remove_one(const char *path);                                          /* файл или пустая папка, как fs_remove */
bool vfs_rename(const char *from, const char *to, char *err, int errsz);       /* в пределах одного хранилища */
long long vfs_size(const char *path);                                          /* -1 — нет файла */
long long vfs_free(const char *path);                                          /* -1 — неизвестно */
bool vfs_is_dir(const char *path);

enum { VFS_READ, VFS_WRITE, VFS_UPDATE };   /* WRITE — создать/обрезать, UPDATE — чтение+запись без обрезки */
VfsFile *vfs_open(const char *path, int mode, char *err, int errsz);
long long vfs_fsize(VfsFile *f);
int  vfs_pread(VfsFile *f, void *buf, int len, long long off);                 /* байт прочитано, -1 — ошибка */
int  vfs_pwrite(VfsFile *f, const void *buf, int len, long long off);
void vfs_close(VfsFile *f);

/* Копирует файл или папку целиком. progress(ctx, сделано, всего) в байтах. */
bool vfs_copy(const char *from, const char *to, void (*progress)(void *, long long, long long), void *ctx,
              volatile bool *stop, char *err, int errsz);

/* Подключиться к сетевому хранилищу N и записать пробный файл. */
bool vfs_net_test(int n, char *err, int errsz);
/* Сбросить подключение (после смены настроек). */
void vfs_net_reset(int n);

/* Последний компонент пути и родительская папка. */
const char *vfs_basename(const char *path);
void vfs_parent(const char *path, char *out, int sz);
void vfs_join(const char *dir, const char *name, char *out, int sz);
