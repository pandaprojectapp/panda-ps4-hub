#pragma once
#include <stdbool.h>

/* Поднять RPI: если не слушает 12800 — отправить payload в BinLoader. */
int  rpi_ensure(void);
/* Зарегистрировать и запустить установку PKG по локальному пути. */
/* done_path — куда система кладёт пакет после установки, size — его ожидаемый размер. */
/* cid/cat — content id и категория из PKG: с ними пакет с консоли или USB ставится прямо из файла. */
int  rpi_install(const char *local_path, void (*progress)(void *ud, int pct), void *ud,
                 const char *done_path, long long size, const char *cid, const char *cat);
bool rpi_running(void);
/* Код ошибки установщика PS4 из последнего отказа RPI (0x8099…); 0 — не было. */
unsigned rpi_last_error(void);
/* Сколько секунд установщик PS4 ничего не забирает в текущей установке (0 — идёт или установки нет). */
int  rpi_idle_sec(void);
/* Отменить текущую установку: rpi_install вернёт -18. */
void rpi_cancel(void);
