#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <stdbool.h>
#include <ctype.h>

#include "catalog/catalog.h"
#include "net/http.h"
#include "sys/log.h"

#define MAX_HTML (3u * 1024 * 1024)

static char *span_dup(const char *from, const char *to)
{
    if (!from || !to || to <= from) return NULL;
    size_t n = (size_t)(to - from);
    char *s = malloc(n + 1);
    if (!s) return NULL;
    memcpy(s, from, n);
    s[n] = 0;
    return s;
}

static char *between(const char *start, const char *a, const char *b)
{
    const char *p = strstr(start, a);
    if (!p) return NULL;
    p += strlen(a);
    const char *e = strstr(p, b);
    if (!e) return NULL;
    return span_dup(p, e);
}

/* &amp; &quot; &lt; &gt; &nbsp; &#39; &#124; … — в UTF-8, на месте (результат не длиннее) */
static void decode_entities(char *s)
{
    static const struct { const char *n; const char *v; } E[] = {
        { "&amp;", "&" }, { "&quot;", "\"" }, { "&lt;", "<" }, { "&gt;", ">" }, { "&nbsp;", " " }, { "&apos;", "'" },
    };
    char *d = s;
    for (char *p = s; *p; ) {
        if (*p != '&') { *d++ = *p++; continue; }
        bool done = false;
        for (size_t i = 0; i < sizeof E / sizeof E[0] && !done; i++) {
            size_t l = strlen(E[i].n);
            if (!strncmp(p, E[i].n, l)) { size_t vl = strlen(E[i].v); memcpy(d, E[i].v, vl); d += vl; p += l; done = true; }
        }
        if (!done && p[1] == '#') {
            char *e;
            long c = p[2] == 'x' ? strtol(p + 3, &e, 16) : strtol(p + 2, &e, 10);
            if (*e == ';' && c > 0 && c < 0x10000) {
                if (c < 0x80) *d++ = (char)c;
                else if (c < 0x800) { *d++ = (char)(0xC0 | (c >> 6)); *d++ = (char)(0x80 | (c & 0x3F)); }
                else { *d++ = (char)(0xE0 | (c >> 12)); *d++ = (char)(0x80 | ((c >> 6) & 0x3F)); *d++ = (char)(0x80 | (c & 0x3F)); }
                p = e + 1;
                done = true;
            }
        }
        if (!done) *d++ = *p++;
    }
    *d = 0;
}

static void strip_tags(char *s)
{
    char *d = s;
    bool in = false;
    for (char *p = s; *p; p++) {
        if (*p == '<') { in = true; continue; }
        if (*p == '>') { in = false; continue; }
        if (!in) *d++ = *p;
    }
    *d = 0;
    decode_entities(s);
    d = s + strlen(s);
    while (d > s && (d[-1] == ' ' || d[-1] == '\n' || d[-1] == '\r')) *--d = 0;
}

static char *extract_title(const char *block)
{
    const char *t = strstr(block, "class=\"titl\"");
    if (!t) return NULL;
    t = strstr(t, ">");
    if (!t) return NULL;
    const char *end = strstr(t, "</div>");
    if (!end) return NULL;
    char *raw = span_dup(t + 1, end);
    if (!raw) return NULL;
    strip_tags(raw);
    /* схлопнуть пробелы */
    char *d = raw;
    for (char *p = raw; *p; p++) {
        if (isspace((unsigned char)*p)) {
            if (d > raw && d[-1] == ' ') continue;
            *d++ = ' ';
        } else *d++ = *p;
    }
    *d = 0;
    return raw;
}

static void add_item(Catalog *c, int *cap, CatalogItem *it)
{
    if (c->count == *cap) {
        *cap = *cap ? *cap * 2 : 24;
        c->items = realloc(c->items, (size_t)*cap * sizeof *c->items);
    }
    c->items[c->count++] = *it;
}

/* Разбор списка раздач: одинаков для страниц каталога и результатов поиска.
   only_ps4 — поиск по сайту возвращает и Switch/PS2, оставляем только раздел PS4. */
static Catalog *parse_list(char *html, int page, const char *section, bool only_ps4)
{
    Catalog *c = calloc(1, sizeof *c);
    c->page = page;
    c->section = strdup(section);
    int cap = 0;

    const char *p = html;
    while ((p = strstr(p, "entryID")) != NULL) {
        const char *block = p;
        const char *next = strstr(p + 7, "entryID");
        size_t blen = next ? (size_t)(next - block) : strlen(block);
        char *b = span_dup(block, block + blen);
        if (!b) break;

        CatalogItem it = { 0 };
        it.slug = between(b, "class=\"titl\"", "</a>");
        if (it.slug) {
            /* внутри выделенного куска достаём href */
            char *href = between(it.slug, "href=\"", "\"");
            free(it.slug);
            it.slug = href;
        }
        it.title = extract_title(b);
        it.cover_url = between(b, "id=\"imag\"", "</div>");
        if (it.cover_url) {
            char *src = between(it.cover_url, "src=\"", "\"");
            free(it.cover_url);
            it.cover_url = src;
        }
        char *size = between(b, "Размер: ", "<");
        if (size) {
            strip_tags(size);
            snprintf(it.size_text, sizeof it.size_text, "%s", size);
            free(size);
        }

        /* служебная запись сайта «Где еще загрузить игры?» — не игра */
        if (it.slug && strstr(it.slug, "gde_eshhe_zagruzit")) { free(it.title); it.title = NULL; }

        if (only_ps4 && it.slug && !strstr(it.slug, "igry_dlja_playstation_4/") && !strstr(it.slug, "playstation_4_vr/")) {
            free(it.title);
            it.title = NULL;
        }

        if (it.slug && it.title) {
            const char *last = strrchr(it.slug, '-');
            it.id = last ? atoi(last + 1) : 0;
            /* CUSA из заголовка */
            const char *cusa = strstr(it.title, "CUSA");
            if (cusa && strlen(cusa) >= 9) memcpy(it.cusa, cusa, 9);
            if (it.cover_url && strncmp(it.cover_url, "http", 4) != 0) {
                char abs[400];
                snprintf(abs, sizeof abs, it.cover_url[0] == '/' ? CATALOG_BASE "%s" : CATALOG_BASE "/%s", it.cover_url);
                free(it.cover_url);
                it.cover_url = strdup(abs);
            }
            add_item(c, &cap, &it);
        } else {
            free(it.slug); free(it.title); free(it.cover_url);
        }
        free(b);
        if (!next) break;
        p = next;
    }

    c->total_pages = only_ps4 ? 1 : lg_parse_total_pages(html, page);
    c->has_next = !only_ps4 && c->page < c->total_pages && c->count > 0;
    free(html);
    return c;
}

int lg_parse_total_pages(const char *html, int cur_page)
{
    int max_p = cur_page > 0 ? cur_page : 1;
    if (!html) return max_p;
    const char *blk = strstr(html, "pagesBlockuz1");
    if (!blk) return max_p;
    const char *end = strstr(blk, "</div>");
    if (!end) {
        size_t rem = strlen(blk);
        end = blk + (rem < 4096 ? rem : 4096);
    }

    const char *p = blk;
    while (p < end) {
        if (*p == '<') {
            while (p < end && *p != '>') p++;
            if (p < end) p++;
            continue;
        }
        const char *seg_start = p;
        while (p < end && *p != '<') p++;
        const char *seg_end = p;

        while (seg_start < seg_end && (*seg_start == ' ' || *seg_start == '\t' || *seg_start == '\r' || *seg_start == '\n'))
            seg_start++;
        while (seg_end > seg_start && (seg_end[-1] == ' ' || seg_end[-1] == '\t' || seg_end[-1] == '\r' || seg_end[-1] == '\n'))
            seg_end--;

        size_t len = (size_t)(seg_end - seg_start);
        if (len > 0 && len <= 6) {
            bool all_digits = true;
            for (size_t i = 0; i < len; i++) {
                if (seg_start[i] < '0' || seg_start[i] > '9') { all_digits = false; break; }
            }
            if (all_digits) {
                char buf[8];
                memcpy(buf, seg_start, len);
                buf[len] = '\0';
                int val = atoi(buf);
                if (val > max_p && val < 100000) max_p = val;
            }
        }
    }
    return max_p;
}

Catalog *catalog_page(const char *section_url, int page, int sort_code)
{
    char url[512];
    if (sort_code > 0) snprintf(url, sizeof url, "%s-%d-%d", section_url, page, sort_code);
    else               snprintf(url, sizeof url, "%s-%d", section_url, page);
    char *html = NULL;
    size_t len = 0;
    int st = http_get_mem(url, &html, &len, MAX_HTML);
    for (int tryn = 1; st < 0 && tryn < 5; tryn++) {   /* сразу после запуска сеть бывает ещё не готова (-5) */
        sleep(2);
        free(html); html = NULL;
        st = http_get_mem(url, &html, &len, MAX_HTML);
    }
    if (st != 200 || !html) { log_printf("catalog %s -> %d", url, st); free(html); return NULL; }
    Catalog *c = parse_list(html, page, section_url, false);
    log_printf("catalog page %s -> %d items", url, c->count);
    return c;
}

/* Поиск по сайту: форма uCoz «/load/» (POST a=2&query=..., UTF-8). */
Catalog *catalog_search(const char *query)
{
    static const char hex[] = "0123456789ABCDEF";
    char form[400];
    size_t o = (size_t)snprintf(form, sizeof form, "a=2&query=");
    for (const unsigned char *q = (const unsigned char *)query; *q && o + 4 < sizeof form; q++) {
        if ((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') || (*q >= '0' && *q <= '9')) form[o++] = (char)*q;
        else if (*q == ' ') form[o++] = '+';
        else { form[o++] = '%'; form[o++] = hex[*q >> 4]; form[o++] = hex[*q & 15]; }
    }
    form[o] = 0;
    char *html = NULL;
    size_t len = 0;
    int st = http_post_mem(CATALOG_BASE "/load/", form, &html, &len, MAX_HTML);
    if (st != 200 || !html) { free(html); return NULL; }
    Catalog *c = parse_list(html, 1, query, true);
    log_printf("search '%s' -> %d items", query, c->count);
    return c;
}

void catalog_free(Catalog *c)
{
    if (!c) return;
    for (int i = 0; i < c->count; i++) {
        free(c->items[i].title);
        free(c->items[i].slug);
        free(c->items[i].cover_url);
    }
    free(c->items);
    free(c->section);
    free(c);
}

ItemDetail *catalog_detail(const CatalogItem *item, const char *base_page_url)
{
    char url[1200];
    if (item->slug && strstr(item->slug, "/load/"))
        snprintf(url, sizeof url, CATALOG_BASE "%s", item->slug);
    else
        snprintf(url, sizeof url, "%s", base_page_url);

    char *html = NULL;
    size_t len = 0;
    int st = http_get_mem(url, &html, &len, MAX_HTML);
    if (st != 200 || !html) { log_printf("detail %s -> %d", url, st); free(html); return NULL; }

    ItemDetail *d = calloc(1, sizeof *d);

    char *fw = between(html, "Минимальная версия прошивки", "<br");   /* «</b>: 5.05 <br />» */
    if (fw) {
        strip_tags(fw);   /* бывает и «</b>: 5.05», и «:</b> 9.00» */
        /* берём последний текст после ':' */
        char *colon = strrchr(fw, ':');
        if (colon) {
            char *v = colon + 1;
            while (*v == ' ' || *v == '\n') v++;
            snprintf(d->fw_min, sizeof d->fw_min, "%s", v);
            char *nl = strpbrk(d->fw_min, "\r\n ");
            if (nl) *nl = 0;
        }
        free(fw);
    }

    char *tor = between(html, "download_button_like_stat\" rel=\"nofollow\"", ">");
    if (!tor) tor = between(html, "class=\"download_button_like_stat\"", ">");
    if (tor) {
        char *href = between(tor, "href=\"", "\"");
        if (href) { snprintf(d->torrent, sizeof d->torrent, CATALOG_BASE "%s", href); free(href); }
        free(tor);
    }
    if (!d->torrent[0]) {
        char *id = between(html, "/load/0-0-0-", "-20");
        if (id) { snprintf(d->torrent, sizeof d->torrent, "%s/load/0-0-0-%s-20", CATALOG_BASE, id); free(id); }
    }
    /* после обновления раздачи старый адрес («…_1_02/42-1-0-14747») уводит на главную, а торрент по номеру жив */
    const char *num = item->slug ? strrchr(item->slug, '-') : NULL;
    if (!d->torrent[0] && num && num[1] >= '0' && num[1] <= '9')
        snprintf(d->torrent, sizeof d->torrent, "%s/load/0-0-0-%ld-20", CATALOG_BASE, strtol(num + 1, NULL, 10));

    char *cusa = between(html, "Код диска", "Язык");
    if (cusa) {
        char *c = strstr(cusa, "CUSA");
        if (c && strlen(c) >= 9) { memcpy(d->cusa, c, 9); d->cusa[9] = 0; }
        free(cusa);
    }

    d->desc = between(html, "Описание:", "Скриншоты");
    if (d->desc) strip_tags(d->desc);

    /* короткие поля «<b>Жанр</b>: Indie, Adventure <br />» */
    static const struct { const char *key; size_t off; size_t sz; } F[] = {
        { "Год выпуска", offsetof(ItemDetail, year), sizeof ((ItemDetail *)0)->year },
        { "Жанр", offsetof(ItemDetail, genre), sizeof ((ItemDetail *)0)->genre },
    };
    for (size_t k = 0; k < sizeof F / sizeof F[0]; k++) {
        char *v = between(html, F[k].key, "<br");
        if (!v) continue;
        strip_tags(v);
        const char *t = v;
        while (*t == ':' || *t == ' ' || *t == '\n' || *t == '\r' || *t == '\t') t++;
        snprintf((char *)d + F[k].off, F[k].sz, "%s", t);
        for (char *e = (char *)d + F[k].off + strlen((char *)d + F[k].off); e > (char *)d + F[k].off && (e[-1] == ' ' || e[-1] == '\n'); e--) e[-1] = 0;
        free(v);
    }
    char *lang = between(html, "Язык интерфейса", "<br");
    if (lang) { d->ru = strstr(lang, "Русский") != NULL; free(lang); }

    /* до 4 скриншотов из блока «Скриншоты к игре» */
    char *shots = between(html, "screenImgs", "</ul>");
    if (shots) {
        const char *q = shots;
        while (d->shot_n < 4 && (q = strstr(q, "<img src=\"")) != NULL) {
            q += 10;
            const char *e = strchr(q, '"');
            if (!e) break;
            snprintf(d->shots[d->shot_n], sizeof d->shots[0], "%s%.*s", *q == '/' ? CATALOG_BASE : "", (int)(e - q), q);
            d->shot_n++;
            q = e;
        }
        free(shots);
    }

    d->cover = between(html, "<div id=\"imag\"", "</div>");
    if (d->cover) {
        char *src = between(d->cover, "src=\"", "\"");
        free(d->cover);
        d->cover = src;
        if (d->cover && d->cover[0] == '/') {
            char abs[400];
            snprintf(abs, sizeof abs, CATALOG_BASE "%s", d->cover);
            free(d->cover);
            d->cover = strdup(abs);
        }
    }

    free(html);
    return d;
}

void item_detail_free(ItemDetail *d)
{
    if (!d) return;
    free(d->desc);
    free(d->cover);
    free(d);
}
