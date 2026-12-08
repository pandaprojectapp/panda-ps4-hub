#pragma once
#include <stdbool.h>
#include "app.h"

Catalog *catalog_page(const char *section_url, int page, int sort_code);
int      lg_parse_total_pages(const char *html, int cur_page);
/* Поиск по сайту, только раздачи PS4. */
Catalog *catalog_search(const char *query);
void     catalog_free(Catalog *c);

typedef struct {
    char  fw_min[16];
    char  torrent[300];
    char *cover;
    char *desc;
    char  size_text[32];
    char  cusa[16];
    char  year[8];
    char  genre[64];
    bool  ru;              /* есть русский язык интерфейса */
    char  shots[4][160];   /* скриншоты */
    int   shot_n;
    char  voices[4][32];   /* неофициальные озвучки в раздаче (патчи с RUS_V_…) */
    int   voice_n;
} ItemDetail;

ItemDetail *catalog_detail(const CatalogItem *item, const char *base_page_url);
void item_detail_free(ItemDetail *d);
