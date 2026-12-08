#pragma once
#include <stdbool.h>

void fw_detect(void);
int  fw_major(void);
int  fw_minor(void);

/* Разбирает "9.00", "5.05-9.00", "7.xx". */
int  fw_parse(const char *s);           /* -> major*100 + minor, -1 если нет */
bool fw_range_supports(const char *range, int fw100);
const char *fw_str(void);
