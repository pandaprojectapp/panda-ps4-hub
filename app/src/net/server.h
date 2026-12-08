#include <stdbool.h>

#pragma once

/* Управление приложением по HTTP (порт 8787) — только для отладки. */
void srv_start(void);
/* false — порт 8787 занят другой программой: RPI не сможет забрать пакет. */
bool srv_bound(void);

/* Забирает последнюю команду; 0 — нет. */
int  srv_take_key(void);
bool srv_take_shot(void);

/* Регистрирует локальный файл для отдачи по /i/<id>.pkg (для RPI). */
int  srv_register_file(const char *path);
/* Сколько байт отдано по /i/ и /pkg/ с запуска. */
long long srv_bytes_sent(void);
bool srv_take_search(char *out, int sz);
