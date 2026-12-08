#pragma once
#include <stdbool.h>

/* Обновление приложения из релизов GitHub. Ставит пользователь сам: Package Installer GoldHEN. */
typedef enum { UPD_IDLE, UPD_CHECKING, UPD_LATEST, UPD_AVAILABLE, UPD_DOWNLOADING, UPD_DONE, UPD_ERROR } UpdState;

void        upd_check(bool quiet);   /* quiet — при запуске: сообщить, только если есть новая версия */
void        upd_download(void);
UpdState    upd_state(void);
void        upd_text(char *out, int n);   /* строка для «Настроек» */
const char *upd_poll(void);              /* сообщение для всплывашки (главный поток), NULL — нет */
int         upd_vercmp(const char *a, const char *b);
