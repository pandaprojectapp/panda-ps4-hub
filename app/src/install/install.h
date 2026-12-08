#pragma once
#include <stdint.h>
#include <stdbool.h>

int  inst_init(void);

/* Разбор PARAM.SFO внутри PKG: content id, title id, требуемая прошивка. */
bool inst_pkg_info(const char *pkg, char *content_id, int cid_sz, char *title_id, int tid_sz, int *sys_ver,
                   char *category, int cat_sz);

/* Установить PKG. Блокирующая, прогресс 0..100 через колбэк. */
typedef void (*InstProgress)(void *ud, int pct);
int  inst_install(const char *pkg, InstProgress cb, void *ud);
/* Текст для пользователя по коду inst_install: что случилось и что сделать. NULL для 0. */
const char *inst_strerror(int rc);

/* Какие файлы торрента ставить на прошивке fw100 (major*100+minor). */
/* voice — выбранная неофициальная озвучка ("" — оригинальная): патчи с другой озвучкой пропускаем. */
/* title — название раздачи: по CUSA в нём выбираем регион, если в файлах их несколько */
int  inst_plan(const char *const *files, const uint64_t *sizes, int n, int fw100, const char *voice, const char *title,
                int *out, int max_out, char *reason, int reason_sz);
/* Метка озвучки сразу после «RUS_V_» (p указывает на неё): «GamesVoice__BP.pkg» → "GamesVoice". */
void inst_voice_copy(const char *p, char *out, int sz);

/* Строковое поле PARAM.SFO (psf — указатель на "\0PSF"). */
#include <stddef.h>
bool sfo_str(const unsigned char *psf, size_t avail, const char *key, char *out, int out_sz);

/* Удалить установленную игру вместе с патчем. 0 — успех, иначе код ошибки PS4. */
int  inst_uninstall(const char *tid);
/* Поставить PKG с диска (путь вне песочницы), в том числе поверх того же приложения. */
