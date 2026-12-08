#pragma once
#include <stdbool.h>
void screens_draw_catalog(void);
void screens_draw_item(void);
void screens_draw_downloads(void);
void screens_draw_library(void);
void screens_draw_homebrew(void);
void screens_draw_settings(void);

void screens_start_catalog(int page);
void screens_start_detail(void);
void screens_poll_jobs(void);
void screens_cover_request(const char *url);
const char *screens_detail_torrent(void);
const char *screens_current_title(void);

void screens_start_library(void);
int  screens_library_count(void);

void screens_settings_refresh(void);
void screens_settings_toggle(int row, int dir);
void screens_settings_poll(void);
int screens_settings_rows(void);
/* ○ на подстранице настроек: true — вернулись на главную */
bool screens_settings_back(void);
/* Системная клавиатура для «Файлов»: имя новой папки или новое имя (init — текущее). */
void screens_ime_files(bool mkdir, const char *init);

void screens_draw_search(void);
void screens_draw_wishlist(void);
/* Клавиши экранов каталога, поиска, избранного, карточки и библиотеки; true — обработано. */
bool screens_key(int key);
void screens_search(const char *q);
