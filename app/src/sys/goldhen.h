#pragma once
#include <stdbool.h>

/* Временный выход из песочницы через GoldHEN SDK (syscall 500).
   Пока «снаружи», корень ФС — настоящий: /app0 недоступен, /user и /system_data видны.
   Держать окно коротким; вызовы не вложенные, сериализуются мьютексом. */
bool gh_enter(void);
void gh_leave(void);

/* «2.4b18.7» или «SDK 1.00», если баннер не найден; "" — GoldHEN нет. */
const char *gh_version(void);

/* Системное уведомление-всплывашка. */
void gh_notify(const char *text);
