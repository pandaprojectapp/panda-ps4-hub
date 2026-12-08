#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

typedef enum {
    BT_IDLE = 0,
    BT_CHECK,          /* сверка уже скачанного */
    BT_TRACKER,
    BT_DOWNLOAD,
    BT_DONE,
    BT_ERROR,
    BT_STOPPED,
    BT_SEED            /* всё скачано, раздаём (bt_seed) */
} BtState;

typedef struct BtFile {
    char     path[512];
    uint64_t length;
    uint64_t offset;
} BtFile;

typedef struct BtTorrent BtTorrent;

/* flat — файлы прямо в download_dir, иначе в download_dir/<имя раздачи>. */
BtTorrent *bt_parse(const char *data, size_t len, const char *download_dir, bool flat);
void bt_free(BtTorrent *t);

int   bt_start(BtTorrent *t);
void  bt_stop(BtTorrent *t);

BtState bt_state(const BtTorrent *t);
float bt_progress(const BtTorrent *t);
double bt_speed(const BtTorrent *t);      /* байт/с */
const char *bt_name(const BtTorrent *t);
const char *bt_error(const BtTorrent *t);
uint64_t bt_done_bytes(const BtTorrent *t);
uint64_t bt_total_bytes(const BtTorrent *t);
uint64_t bt_up_bytes(const BtTorrent *t);   /* отдано за этот запуск */
double bt_up_speed(const BtTorrent *t);
/* Докачав, не останавливаться, а раздавать (состояние BT_SEED) до bt_stop. Можно менять на ходу. */
void  bt_seed(BtTorrent *t, bool on);
int   bt_peers(const BtTorrent *t);
const char *bt_dir(const BtTorrent *t);
/* Список файлов торрента (для выбора PKG и установки). */
int   bt_file_count(const BtTorrent *t);
const char *bt_file_path(const BtTorrent *t, int i);
uint64_t bt_file_size(const BtTorrent *t, int i);
/* Полный путь к скачанному файлу. */
void  bt_file_full(const BtTorrent *t, int i, char *out, int sz);
/* Качать только эти файлы (idx == NULL — все). Вызывать до bt_start. */
void  bt_select(BtTorrent *t, const int *idx, int n);
/* Все куски файла скачаны и проверены. */
bool  bt_file_complete(BtTorrent *t, int i);
