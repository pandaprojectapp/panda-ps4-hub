#include "sys/wishlist.h"
#include "sys/fs.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static CatalogItem *s_items;
static int          s_count;
static int          s_cap;
static char         s_path[512] = HUB_ROOT "/wishlist.txt";

static void free_item(CatalogItem *it)
{
    free(it->title);
    free(it->slug);
    free(it->cover_url);
    memset(it, 0, sizeof *it);
}

static void clear_mem(void)
{
    for (int i = 0; i < s_count; i++) free_item(&s_items[i]);
    free(s_items);
    s_items = NULL;
    s_count = 0;
    s_cap = 0;
}

static int find_index(const CatalogItem *it)
{
    if (!it) return -1;
    bool has_slug = it->slug && it->slug[0];
    for (int i = 0; i < s_count; i++) {
        if (has_slug && s_items[i].slug && strcmp(s_items[i].slug, it->slug) == 0)
            return i;
        if (it->id > 0 && s_items[i].id == it->id)
            return i;
    }
    return -1;
}

static char *dup_clean(const char *src)
{
    if (!src) return NULL;
    size_t len = strlen(src);
    char *out = malloc(len + 1);
    if (!out) return NULL;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)src[i];
        out[i] = (c == '\t' || c == '\r' || c == '\n') ? ' ' : (char)c;
    }
    out[len] = '\0';
    return out;
}

static void copy_fixed_clean(char *dst, size_t dst_sz, const char *src)
{
    if (!dst || !dst_sz) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t i = 0;
    for (; i + 1 < dst_sz && src[i]; i++) {
        unsigned char c = (unsigned char)src[i];
        dst[i] = (c == '\t' || c == '\r' || c == '\n') ? ' ' : (char)c;
    }
    dst[i] = '\0';
}

static bool buf_append(char **buf, size_t *len, size_t *cap, const char *s, size_t slen)
{
    if (*len + slen + 1 > *cap) {
        size_t ncap = *cap ? *cap : 1024;
        while (ncap < *len + slen + 1) ncap *= 2;
        char *nbuf = realloc(*buf, ncap);
        if (!nbuf) return false;
        *buf = nbuf;
        *cap = ncap;
    }
    memcpy(*buf + *len, s, slen);
    *len += slen;
    (*buf)[*len] = '\0';
    return true;
}

static bool save_list(void)
{
    char *buf = NULL;
    size_t len = 0, cap = 0;
    char line[2048];
    for (int i = 0; i < s_count; i++) {
        const CatalogItem *it = &s_items[i];
        char *cov = dup_clean(it->cover_url ? it->cover_url : "");
        char *slg = dup_clean(it->slug ? it->slug : "");
        char *ttl = dup_clean(it->title ? it->title : "");
        if (!cov || !slg || !ttl) {
            free(cov); free(slg); free(ttl);
            free(buf);
            return false;
        }
        int n = snprintf(line, sizeof line, "%d\t%s\t%s\t%s\t%s\t%s\n",
                         it->id, it->cusa, it->size_text, cov, slg, ttl);
        free(cov); free(slg); free(ttl);
        if (n < 0) { free(buf); return false; }
        size_t wlen = (size_t)n < sizeof line ? (size_t)n : sizeof line - 1;
        if (!buf_append(&buf, &len, &cap, line, wlen)) {
            free(buf);
            return false;
        }
    }
    bool ok = fs_write_file(s_path, buf ? buf : "", len);
    free(buf);
    return ok;
}

static bool append_item_mem(const CatalogItem *src)
{
    if (!src || !src->slug || !src->slug[0] || !src->title || !src->title[0]) return false;
    if (s_count >= WISHLIST_MAX) return false;
    if (s_count == s_cap) {
        int ncap = s_cap ? s_cap * 2 : 16;
        if (ncap > WISHLIST_MAX) ncap = WISHLIST_MAX;
        CatalogItem *arr = realloc(s_items, sizeof *arr * (size_t)ncap);
        if (!arr) return false;
        s_items = arr;
        s_cap = ncap;
    }
    CatalogItem dst = {0};
    dst.title = dup_clean(src->title);
    dst.slug = dup_clean(src->slug);
    dst.cover_url = src->cover_url && src->cover_url[0] ? dup_clean(src->cover_url) : NULL;
    if (!dst.title || !dst.slug || (src->cover_url && src->cover_url[0] && !dst.cover_url)) {
        free_item(&dst);
        return false;
    }
    copy_fixed_clean(dst.cusa, sizeof dst.cusa, src->cusa);
    copy_fixed_clean(dst.size_text, sizeof dst.size_text, src->size_text);
    dst.id = src->id;
    s_items[s_count++] = dst;
    return true;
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

void wishlist_load_file(const char *path)
{
    clear_mem();
    snprintf(s_path, sizeof s_path, "%s", path && path[0] ? path : HUB_ROOT "/wishlist.txt");
    size_t len = 0;
    char *raw = fs_read_file(s_path, &len);
    if (!raw) return;

    char *p = raw;
    while (*p && s_count < WISHLIST_MAX) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = '\0';
        size_t l = strlen(p);
        if (l > 0 && p[l - 1] == '\r') p[--l] = '\0';

        if (l > 0 && p[0] != '#') {
            char *cols[6] = {0};
            if (split_tsv(p, cols, 6) == 6 && cols[4][0] && cols[5][0]) {
                CatalogItem it = {0};
                it.id = atoi(cols[0]);
                snprintf(it.cusa, sizeof it.cusa, "%s", cols[1]);
                snprintf(it.size_text, sizeof it.size_text, "%s", cols[2]);
                it.cover_url = cols[3][0] ? cols[3] : NULL;
                it.slug = cols[4];
                it.title = cols[5];
                if (find_index(&it) < 0) append_item_mem(&it);
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
    free(raw);
}

void wishlist_load(void)
{
    wishlist_load_file(HUB_ROOT "/wishlist.txt");
}

int wishlist_count(void)
{
    return s_count;
}

const CatalogItem *wishlist_get(int idx)
{
    if (idx < 0 || idx >= s_count) return NULL;
    return &s_items[idx];
}

bool wishlist_has(const CatalogItem *it)
{
    return find_index(it) >= 0;
}

bool wishlist_toggle(const CatalogItem *it)
{
    if (!it || !it->slug || !it->slug[0] || !it->title || !it->title[0]) return false;
    int idx = find_index(it);
    if (idx >= 0) {
        wishlist_remove_at(idx);
        return false;
    }
    if (s_count >= WISHLIST_MAX) {
        free_item(&s_items[WISHLIST_MAX - 1]);
        s_count = WISHLIST_MAX - 1;
    }
    if (!append_item_mem(it)) return false;
    /* Новый элемент переносим в начало списка (новейшие сверху). */
    if (s_count > 1) {
        CatalogItem newest = s_items[s_count - 1];
        memmove(s_items + 1, s_items, sizeof *s_items * (size_t)(s_count - 1));
        s_items[0] = newest;
    }
    save_list();
    return true;
}

void wishlist_remove_at(int idx)
{
    if (idx < 0 || idx >= s_count) return;
    free_item(&s_items[idx]);
    if (idx + 1 < s_count)
        memmove(s_items + idx, s_items + idx + 1, sizeof *s_items * (size_t)(s_count - idx - 1));
    s_count--;
    save_list();
}

void wishlist_clear(void)
{
    clear_mem();
    save_list();
}
