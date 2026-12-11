#pragma once

#include <SDL.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#define APP_VERSION   "3.0.5"
#define APP_TITLE     "Panda PS4 Hub"

/* Куда пишем данные. /data доступен на запись всегда. */
#define HUB_ROOT      "/data/ps4hub"
#define HUB_DOWNLOADS HUB_ROOT "/downloads"
#define HUB_CACHE     HUB_ROOT "/cache"
#define HUB_LOG       HUB_ROOT "/log.txt"

#define CATALOG_BASE   "https://love-games1.net"
#define CATALOG_PS4    CATALOG_BASE "/load/igry_dlja_konsolej/igry_dlja_playstation_4/42"
#define CATALOG_PS4_VR CATALOG_BASE "/load/igry_dlja_konsolej/playstation_4_vr/43"

/* Палитра: тёмный минимализм, один акцент. */
#define COLOR_BG      0x0e1014
#define COLOR_PANEL   0x15181d   /* боковая панель */
#define COLOR_PANEL2  0x1d2128   /* карточки, выделение */
#define COLOR_LINE    0x2a2f38
#define COLOR_TEXT    0xeef1f5
#define COLOR_DIM     0x8a93a3
#define COLOR_ACCENT  0x5b8cff
#define COLOR_OK      0x3cc88a
#define COLOR_WARN    0xf0b354
#define COLOR_ERR     0xf0646e
#define COLOR_LIKE    0xe05272

typedef enum {
    SCREEN_CATALOG = 0,
    SCREEN_ITEM,
    SCREEN_DOWNLOADS,
    SCREEN_LIBRARY,
    SCREEN_HOMEBREW,
    SCREEN_SETTINGS,
    SCREEN_SEARCH,
    SCREEN_FILES,
    SCREEN_WISHLIST,
    SCREEN_COUNT
} Screen;

typedef struct CatalogItem {
    char *title;
    char *slug;        /* относительный путь страницы */
    char *cover_url;
    char  cusa[16];
    char  size_text[24];
    int   id;
} CatalogItem;

typedef struct Catalog {
    CatalogItem *items;
    int count;
    int page;
    int total_pages;
    int total_items;
    char *section;     /* URL раздела без номера страницы */
    bool has_next;
} Catalog;

typedef struct Job Job;

typedef struct App {
    SDL_Surface *fb;
    int W, H;
    bool quit;
    bool redraw;
    Screen screen;
    Screen prev_screen;

    int fw_major, fw_minor;   /* прошивка консоли */
    int inner_fw;             /* inner FW, для инсталлера */

    Catalog *cat;
    int sel;
    int scroll;
    int cat_fw_filter;        /* 0 = все, иначе минимальная FW */

    Catalog *detail;
    int detail_idx;

    Job *job;
    char status[512];
    uint32_t status_until;
    bool status_is_error;

    Catalog *search;          /* результаты поиска */
    char search_q[96];
    Screen item_from;         /* куда вернуться из карточки: каталог или поиск */
    bool ime_open;            /* системная клавиатура на экране — ввод не обрабатываем */

    long long free_bytes;     /* свободно во внутренней памяти, -1 — неизвестно */
} App;

extern App g_app;

void app_status(const char *fmt, ...);
void app_error(const char *fmt, ...);
