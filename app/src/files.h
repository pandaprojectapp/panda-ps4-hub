#pragma once
#include <stdbool.h>

/* Экран «Файлы»: хранилища (память консоли, USB, сетевые), папки, копирование, установка PKG. */
void files_open(void);
void files_draw(void);
bool files_key(int key);   /* false — ○ на списке хранилищ: уйти с экрана */
void files_poll(void);
/* Текст с системной клавиатуры: mkdir — новая папка, иначе новое имя. */
void files_ime_done(bool mkdir, const char *text);
