#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "app.h"

#define GENRE_RUS       (1u << 0)
#define GENRE_ACTION    (1u << 1)
#define GENRE_ADVENTURE (1u << 2)
#define GENRE_RPG       (1u << 3)
#define GENRE_SHOOTER   (1u << 4)
#define GENRE_RACING    (1u << 5)
#define GENRE_HORROR    (1u << 6)
#define GENRE_FIGHTING  (1u << 7)
#define GENRE_PLATFORM  (1u << 8)
#define GENRE_STRATEGY  (1u << 9)
#define GENRE_SPORTSIM  (1u << 10)
#define GENRE_ARCADE    (1u << 11)

typedef struct {
    const char *name;
    const char *section;   /* URL раздела на сайте для живых вкладок или NULL для индекса */
    int         sort_code; /* код сортировки uCoz (0 = по умолчанию) */
    uint32_t    mask;      /* маска жанра для локального индекса */
    bool        is_live;
} CatDef;

int           cat_count(void);
const CatDef *cat_get(int idx);

void          genres_load(void);
void          genres_load_file(const char *path);
void          genres_free(void);
int           genres_total(void);
int           genres_count(uint32_t mask);
Catalog      *genres_page(uint32_t mask, int page, int per_page);
/* Поиск по всему индексу PS4: каждое слово запроса — начало слова в названии (или CUSA). */
Catalog      *genres_search(const char *query, int max);
void          search_norm(const char *in, char *out, size_t sz);
