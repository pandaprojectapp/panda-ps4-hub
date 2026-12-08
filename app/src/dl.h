#pragma once
#include <stdbool.h>
#include <stddef.h>

typedef enum {
    DL_FETCH = 0,
    DL_TRACKER,
    DL_DOWNLOAD,
    DL_INSTALL,
    DL_DONE,
    DL_ERROR,
    DL_PAUSED,
    DL_SEED       /* скачано, раздаём */
} DlState;

typedef struct Download Download;

/* «[PS4] Subnautica (CUSA13529) [1.22] [Repack]» -> «Subnautica», ver — последнее [..] («Repack»). ver может быть NULL. */
void dl_clean_title(const char *t, char *name, size_t nsz, char *ver, size_t vsz);
Download *dl_add(const char *torrent_url, const char *title, const char *cover_url, const char *voice);   /* voice: "" — оригинальная озвучка */
const char *dl_cover(Download *d);
void      dl_poll(void);
void      dl_restore(void);   /* поднять незавершённые загрузки прошлого запуска */
int       dl_count(void);
Download *dl_get(int i);
void      dl_remove(int i);

DlState  dl_state(Download *d);
float    dl_progress(Download *d);
double   dl_speed(Download *d);
double   dl_total(Download *d);   /* байт к скачиванию */
const char *dl_title(Download *d);
const char *dl_status(Download *d);
int      dl_pct_install(Download *d);
void     dl_pause(Download *d);   /* на раздаче — закончить раздачу */

/* Файлы торрента и ручной выбор (только когда торрент уже получен). */
int      dl_file_count(Download *d);
const char *dl_file_path(Download *d, int i);
double   dl_file_size(Download *d, int i);
void     dl_files_get(Download *d, bool *on);         /* on[dl_file_count] — что сейчас качаем */
bool     dl_files_set(Download *d, const bool *on);   /* false — нельзя, ошибка уже показана */
