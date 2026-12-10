#include "catalog/genres.h"
#include "sys/fs.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const CatDef k_cats[] = {
    { "Новинки",       CATALOG_PS4,     0, 0,               true  },
    { "Популярные",    CATALOG_PS4,    10, 0,               true  },
    { "По рейтингу",   CATALOG_PS4,     6, 0,               true  },
    { "По алфавиту",   CATALOG_PS4,     3, 0,               true  },
    { "PS4 VR",        CATALOG_PS4_VR,  0, 0,               true  },
    { "На русском",    NULL,            0, GENRE_RUS,       false },
    { "Экшен",         NULL,            0, GENRE_ACTION,    false },
    { "Приключения",   NULL,            0, GENRE_ADVENTURE, false },
    { "RPG",           NULL,            0, GENRE_RPG,       false },
    { "Шутеры",        NULL,            0, GENRE_SHOOTER,   false },
    { "Гонки",         NULL,            0, GENRE_RACING,    false },
    { "Хоррор",        NULL,            0, GENRE_HORROR,    false },
    { "Файтинги",      NULL,            0, GENRE_FIGHTING,  false },
    { "Платформеры",   NULL,            0, GENRE_PLATFORM,  false },
    { "Стратегии",     NULL,            0, GENRE_STRATEGY,  false },
    { "Спорт и сим.",  NULL,            0, GENRE_SPORTSIM,  false },
    { "Аркады и инди", NULL,            0, GENRE_ARCADE,    false },
};

typedef struct {
    uint32_t mask;
    int      id;
    char     cusa[16];
    char     size_text[24];
    char    *cover_rel;
    char    *slug;
    char    *title;
    char    *norm;   /* название и CUSA для поиска, см. search_norm */
} GenreEntry;

static GenreEntry *s_entries;
static int         s_total;
static int         s_cap;

int cat_count(void)
{
    return (int)(sizeof k_cats / sizeof k_cats[0]);
}

const CatDef *cat_get(int idx)
{
    if (idx < 0 || idx >= cat_count()) return &k_cats[0];
    return &k_cats[idx];
}

void genres_free(void)
{
    for (int i = 0; i < s_total; i++) {
        free(s_entries[i].cover_rel);
        free(s_entries[i].slug);
        free(s_entries[i].title);
        free(s_entries[i].norm);
    }
    free(s_entries);
    s_entries = NULL;
    s_total = 0;
    s_cap = 0;
}

static int split_tsv(char *line, char *cols[], int max_cols)
{
    int n = 0;
    char *p = line;
    while (n < max_cols) {
        cols[n++] = p;
        char *tab = strchr(p, '\t');
        if (!tab) break;
        *tab = '\0';
        p = tab + 1;
    }
    return n;
}

/* Для поиска: строчные буквы (латиница с диакритикой → без неё, кириллица, ё → е), апострофы
   выкидываем («Director's» → «directors»), остальные знаки → пробел, римские II…X → цифры.
   Результат — слова через один пробел. */
void search_norm(const char *in, char *out, size_t sz)
{
    static const char lat1[] = "aaaaaaaceeeeiiiidnooooo ouuuuy y";   /* U+00E0…U+00FF */
    char tmp[1024];
    size_t o = 0;
    const unsigned char *p = (const unsigned char *)in;
    while (*p && o + 3 < sizeof tmp) {
        unsigned c = *p;
        if (c < 0x80) {
            if (c >= 'A' && c <= 'Z') tmp[o++] = (char)(c + 32);
            else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) tmp[o++] = (char)c;
            else if (c != '\'') tmp[o++] = ' ';
            p++;
        } else if (c == 0xD0 || c == 0xD1) {                     /* кириллица */
            unsigned c2 = p[1];
            if (!c2) break;
            unsigned cp = ((c & 0x1F) << 6) | (c2 & 0x3F);
            if (cp >= 0x410 && cp <= 0x42F) cp += 0x20;            /* А-Я */
            if (cp == 0x401 || cp == 0x451) cp = 0x435;            /* Ё ё → е */
            tmp[o++] = (char)(0xC0 | (cp >> 6));
            tmp[o++] = (char)(0x80 | (cp & 0x3F));
            p += 2;
        } else if (c == 0xC3 && p[1]) {                            /* Latin-1: é → e */
            unsigned cp = 0xC0 + (p[1] & 0x3F);
            if (cp >= 0xC0 && cp <= 0xDE) cp += 0x20;
            char l = cp >= 0xE0 ? lat1[cp - 0xE0] : 's';   /* 0xDF — ß */
            tmp[o++] = l == ' ' ? ' ' : l;
            p += 2;
        } else if (c == 0xE2 && p[1] == 0x80 && p[2] == 0x99) {   /* ’ — как апостроф */
            p += 3;
        } else {                                                   /* прочие символы (™, –, «») — разделитель */
            tmp[o++] = ' ';
            p++;
            while ((*p & 0xC0) == 0x80) p++;
        }
    }
    tmp[o] = 0;

    static const char *const roman[] = { "ii", "iii", "iv", "v", "vi", "vii", "viii", "ix", "x" };
    size_t w = 0;
    if (sz) out[0] = 0;
    char *save = NULL;
    for (char *t = strtok_r(tmp, " ", &save); t; t = strtok_r(NULL, " ", &save)) {
        char num[4];
        for (int r = 0; r < 9; r++) if (!strcmp(t, roman[r])) { snprintf(num, sizeof num, "%d", r + 2); t = num; break; }
        size_t l = strlen(t);
        if (w + l + 2 > sz) break;
        if (w) out[w++] = ' ';
        memcpy(out + w, t, l);
        w += l;
        out[w] = 0;
    }
}

static bool add_entry(uint32_t mask, int id, const char *cusa, const char *sz,
                      const char *cov, const char *slug, const char *title)
{
    if (!slug || !slug[0] || !title || !title[0]) return false;
    if (s_total == s_cap) {
        int ncap = s_cap ? s_cap * 2 : 256;
        GenreEntry *arr = realloc(s_entries, sizeof *arr * (size_t)ncap);
        if (!arr) return false;
        s_entries = arr;
        s_cap = ncap;
    }
    GenreEntry e = {0};
    e.mask = mask;
    e.id = id;
    snprintf(e.cusa, sizeof e.cusa, "%s", cusa ? cusa : "");
    snprintf(e.size_text, sizeof e.size_text, "%s", sz ? sz : "");
    e.cover_rel = (cov && cov[0]) ? strdup(cov) : NULL;
    e.slug = strdup(slug);
    e.title = strdup(title);
    char hay[600], nrm[700];
    snprintf(hay, sizeof hay, "%s %s", title, e.cusa);
    search_norm(hay, nrm, sizeof nrm);
    e.norm = strdup(nrm);
    if (!e.slug || !e.title || !e.norm || (cov && cov[0] && !e.cover_rel)) {
        free(e.cover_rel);
        free(e.slug);
        free(e.title);
        free(e.norm);
        return false;
    }
    s_entries[s_total++] = e;
    return true;
}

void genres_load_file(const char *path)
{
    genres_free();
    if (!path || !path[0]) return;
    size_t len = 0;
    char *raw = fs_read_file(path, &len);
    if (!raw) return;

    char *p = raw;
    while (*p) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = '\0';
        size_t l = strlen(p);
        if (l > 0 && p[l - 1] == '\r') p[--l] = '\0';

        if (l > 0 && p[0] != '#') {
            char *cols[7] = {0};
            if (split_tsv(p, cols, 7) == 7 && cols[5][0] && cols[6][0]) {
                uint32_t mask = (uint32_t)strtoul(cols[0], NULL, 16);
                int id = atoi(cols[1]);
                add_entry(mask, id, cols[2], cols[3], cols[4], cols[5], cols[6]);
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
    free(raw);
}

void genres_load(void)
{
    genres_load_file(HUB_ROOT "/genres.tsv");
    if (s_total == 0) genres_load_file("/app0/assets/genres.tsv");
}

int genres_total(void)
{
    return s_total;
}

static bool match_mask(const GenreEntry *e, uint32_t mask)
{
    return mask == 0 || (e->mask & mask) != 0;
}

int genres_count(uint32_t mask)
{
    if (mask == 0) return s_total;
    int n = 0;
    for (int i = 0; i < s_total; i++) {
        if (match_mask(&s_entries[i], mask)) n++;
    }
    return n;
}

Catalog *genres_page(uint32_t mask, int page, int per_page)
{
    if (per_page <= 0) per_page = 15;
    int total = genres_count(mask);
    int total_pages = total > 0 ? (total + per_page - 1) / per_page : 1;
    if (page < 1) page = 1;
    if (page > total_pages) page = total_pages;

    Catalog *c = calloc(1, sizeof *c);
    if (!c) return NULL;
    c->page = page;
    c->total_pages = total_pages;
    c->total_items = total;
    c->has_next = page < total_pages;

    if (total == 0) return c;

    int start = (page - 1) * per_page;
    int take = total - start;
    if (take > per_page) take = per_page;

    c->items = calloc((size_t)take, sizeof *c->items);
    if (!c->items) {
        free(c);
        return NULL;
    }

    int matched = 0;
    int idx = 0;
    for (int i = 0; i < s_total && idx < take; i++) {
        const GenreEntry *e = &s_entries[i];
        if (!match_mask(e, mask)) continue;
        if (matched++ < start) continue;

        CatalogItem *it = &c->items[idx];
        it->title = strdup(e->title);
        it->slug = strdup(e->slug);
        if (e->cover_rel && e->cover_rel[0]) {
            if (strncmp(e->cover_rel, "http", 4) == 0) {
                it->cover_url = strdup(e->cover_rel);
            } else {
                char abs[512];
                snprintf(abs, sizeof abs, e->cover_rel[0] == '/' ? CATALOG_BASE "%s" : CATALOG_BASE "/%s", e->cover_rel);
                it->cover_url = strdup(abs);
            }
        }
        snprintf(it->cusa, sizeof it->cusa, "%s", e->cusa);
        snprintf(it->size_text, sizeof it->size_text, "%s", e->size_text);
        it->id = e->id;
        if (!it->title || !it->slug) {
            c->count = idx + 1;
            /* освобождаем частично заполненный элемент корректно */
            for (int k = 0; k < c->count; k++) {
                free(c->items[k].title);
                free(c->items[k].slug);
                free(c->items[k].cover_url);
            }
            free(c->items);
            free(c);
            return NULL;
        }
        idx++;
    }
    c->count = idx;
    return c;
}

/* ---- поиск по индексу: поиск сайта отдаёт ~50 раздач всех платформ и теряет игры PS4 ---- */

typedef struct { int idx; int score; } Hit;

static int hit_cmp(const void *a, const void *b)
{
    const Hit *x = a, *y = b;
    if (x->score != y->score) return x->score - y->score;
    size_t lx = strlen(s_entries[x->idx].title), ly = strlen(s_entries[y->idx].title);
    if (lx != ly) return lx < ly ? -1 : 1;
    return s_entries[y->idx].id - s_entries[x->idx].id;   /* новее — выше */
}

static void nospace(const char *in, char *out, size_t sz)
{
    size_t o = 0;
    for (; *in && o + 1 < sz; in++) if (*in != ' ') out[o++] = *in;
    out[o] = 0;
}

/* Каждое слово запроса — начало какого-то слова названия. Меньше — лучше, -1 — не подходит. */
static int match_score(const char *hay, char qw[][64], int qn, const char *qflat)
{
    int score = 0, first = -1, prev = -1;
    for (int i = 0; i < qn; i++) {
        size_t ql = strlen(qw[i]);
        int pos = 0, found = -1;
        bool exact = false;
        for (const char *t = hay; *t; pos++) {
            const char *e = strchr(t, ' ');
            size_t tl = e ? (size_t)(e - t) : strlen(t);
            if (tl >= ql && !memcmp(t, qw[i], ql)) { found = pos; exact = tl == ql; break; }
            if (!e) break;
            t = e + 1;
        }
        if (found < 0) {
            /* «spiderman», «2k25», «residentevil» — сравниваем без пробелов */
            char flat[700];
            nospace(hay, flat, sizeof flat);
            return strlen(qflat) >= 4 && strstr(flat, qflat) ? 900 : -1;
        }
        if (first < 0) first = found;
        if (!exact) score += 2;
        if (found < prev) score += 3;   /* слова не по порядку */
        prev = found;
    }
    return score + first * 10;
}

Catalog *genres_search(const char *query, int max)
{
    char q[256];
    search_norm(query, q, sizeof q);
    char qw[8][64];
    int qn = 0;
    char *save = NULL;
    for (char *t = strtok_r(q, " ", &save); t && qn < 8; t = strtok_r(NULL, " ", &save)) {
        if (!strcmp(t, "ps4")) continue;   /* у всех в названии «[PS4]» */
        snprintf(qw[qn++], sizeof qw[0], "%s", t);
    }
    Catalog *c = calloc(1, sizeof *c);
    if (!c) return NULL;
    c->page = c->total_pages = 1;
    if (!qn || !s_total) return c;
    char qflat[256] = "";
    for (int i = 0; i < qn; i++) strncat(qflat, qw[i], sizeof qflat - strlen(qflat) - 1);

    Hit *hits = malloc(sizeof *hits * (size_t)s_total);
    if (!hits) return c;
    int n = 0;
    for (int i = 0; i < s_total; i++) {
        int sc = match_score(s_entries[i].norm, qw, qn, qflat);
        if (sc >= 0) hits[n++] = (Hit){ i, sc };
    }
    qsort(hits, (size_t)n, sizeof *hits, hit_cmp);
    c->total_items = n;
    if (n > max) n = max;
    c->items = calloc((size_t)(n ? n : 1), sizeof *c->items);
    for (int k = 0; c->items && k < n; k++) {
        const GenreEntry *e = &s_entries[hits[k].idx];
        CatalogItem *it = &c->items[c->count];
        it->title = strdup(e->title);
        it->slug = strdup(e->slug);
        if (e->cover_rel) {
            char abs[512];
            snprintf(abs, sizeof abs, !strncmp(e->cover_rel, "http", 4) ? "%s" : e->cover_rel[0] == '/' ? CATALOG_BASE "%s" : CATALOG_BASE "/%s", e->cover_rel);
            it->cover_url = strdup(abs);
        }
        snprintf(it->cusa, sizeof it->cusa, "%s", e->cusa);
        snprintf(it->size_text, sizeof it->size_text, "%s", e->size_text);
        it->id = e->id;
        if (!it->title || !it->slug) { free(it->title); free(it->slug); free(it->cover_url); memset(it, 0, sizeof *it); continue; }
        c->count++;
    }
    free(hits);
    return c;
}
