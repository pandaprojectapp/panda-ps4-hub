/* Растеризация TTF через stb_truetype с кэшем глифов. */
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdbool.h>

#include "ui/stb_truetype.h"
#include "ui/font.h"

#define STB_TRUETYPE_IMPLEMENTATION
#include "ui/stb_truetype_impl.h"

#define CACHE_SLOTS 512

typedef struct Glyph {
    uint32_t cp;
    int w, h, xoff, yoff, adv;
    unsigned char *bm;
    struct Glyph *next;
} Glyph;

struct Font {
    stbtt_fontinfo info;
    unsigned char *data;
    float scale;
    int ascent, descent, line_gap, line_h;
    Glyph *cache[CACHE_SLOTS];
};

static Glyph *glyph_get(Font *f, uint32_t cp)
{
    int slot = (int)(cp % CACHE_SLOTS);
    for (Glyph *g = f->cache[slot]; g; g = g->next)
        if (g->cp == cp) return g;

    Glyph *g = calloc(1, sizeof *g);
    if (!g) return NULL;
    g->cp = cp;
    int adv = 0, lsb = 0;
    stbtt_GetCodepointHMetrics(&f->info, (int)cp, &adv, &lsb);
    g->adv = (int)(adv * f->scale + 0.5f);

    int x0, y0, x1, y1;
    stbtt_GetCodepointBitmapBox(&f->info, (int)cp, f->scale, f->scale, &x0, &y0, &x1, &y1);
    g->w = x1 - x0;
    g->h = y1 - y0;
    g->xoff = x0;
    g->yoff = y0;
    if (g->w > 0 && g->h > 0) {
        g->bm = malloc((size_t)g->w * g->h);
        if (g->bm)
            stbtt_MakeCodepointBitmap(&f->info, g->bm, g->w, g->h, g->w, f->scale, f->scale, (int)cp);
    }
    g->next = f->cache[slot];
    f->cache[slot] = g;
    return g;
}

Font *font_open(const char *path, float size)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    fseek(fp, 0, SEEK_END);
    long len = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (len <= 0) { fclose(fp); return NULL; }

    Font *f = calloc(1, sizeof *f);
    f->data = malloc((size_t)len);
    if (!f->data || fread(f->data, 1, (size_t)len, fp) != (size_t)len) {
        fclose(fp); free(f->data); free(f); return NULL;
    }
    fclose(fp);

    int off = stbtt_GetFontOffsetForIndex(f->data, 0);
    if (off < 0 || !stbtt_InitFont(&f->info, f->data, off)) {
        free(f->data); free(f); return NULL;
    }
    f->scale = stbtt_ScaleForPixelHeight(&f->info, size);
    int a, d, lg;
    stbtt_GetFontVMetrics(&f->info, &a, &d, &lg);
    f->ascent  = (int)(a * f->scale);
    f->descent = (int)(d * f->scale);
    f->line_gap = (int)(lg * f->scale);
    f->line_h   = f->ascent - f->descent + f->line_gap;
    return f;
}

int font_line_height(const Font *f) { return f->line_h; }

static int next_cp(const char **s)
{
    const unsigned char *p = (const unsigned char *)*s;
    uint32_t cp; int n;
    if (p[0] < 0x80)            { cp = p[0]; n = 1; }
    else if ((p[0] & 0xE0) == 0xC0) { cp = p[0] & 0x1F; n = 2; }
    else if ((p[0] & 0xF0) == 0xE0) { cp = p[0] & 0x0F; n = 3; }
    else if ((p[0] & 0xF8) == 0xF0) { cp = p[0] & 0x07; n = 4; }
    else { cp = '?'; n = 1; }
    for (int i = 1; i < n; i++) {
        if ((p[i] & 0xC0) != 0x80) { n = i; break; }
        cp = (cp << 6) | (p[i] & 0x3F);
    }
    *s += n;
    return (int)cp;
}

int font_width(const Font *f, const char *s)
{
    int w = 0;
    Font *m = (Font *)f;
    while (*s) {
        int cp = next_cp(&s);
        if (cp == '\n') break;
        Glyph *g = glyph_get(m, (uint32_t)cp);
        if (g) w += g->adv;
    }
    return w;
}

int font_measure(const Font *f, const char *s, int max_w)
{
    int lines = 1, line_w = 0;
    Font *m = (Font *)f;
    while (*s) {
        int cp = next_cp(&s);
        if (cp == '\n') { lines++; line_w = 0; continue; }
        Glyph *g = glyph_get(m, (uint32_t)cp);
        if (!g) continue;
        if (line_w + g->adv > max_w && line_w > 0) { lines++; line_w = 0; }
        line_w += g->adv;
    }
    return lines * f->line_h;
}

static void blend(SDL_Surface *dst, int x, int y, uint32_t rgb, int a)
{
    if (x < 0 || y < 0 || x >= dst->w || y >= dst->h) return;
    const SDL_PixelFormat *f = dst->format;
    if (f->BytesPerPixel != 4) return;
    uint32_t *p = (uint32_t *)((uint8_t *)dst->pixels + y * dst->pitch) + x;
    uint32_t c = *p;
    int dr = (int)((c & f->Rmask) >> f->Rshift);
    int dg = (int)((c & f->Gmask) >> f->Gshift);
    int db = (int)((c & f->Bmask) >> f->Bshift);
    int nr = (dr * (255 - a) + ((int)((rgb >> 16) & 0xff)) * a) / 255;
    int ng = (dg * (255 - a) + ((int)((rgb >> 8) & 0xff)) * a) / 255;
    int nb = (db * (255 - a) + ((int)(rgb & 0xff)) * a) / 255;
    *p = (c & f->Amask) | ((uint32_t)nr << f->Rshift) | ((uint32_t)ng << f->Gshift) | ((uint32_t)nb << f->Bshift);
}

int font_draw(const Font *f, SDL_Surface *dst, int x, int y, uint32_t rgb, const char *s)
{
    Font *m = (Font *)f;
    int start = x;
    while (*s) {
        int cp = next_cp(&s);
        if (cp == '\n') { x = start; y += f->line_h; continue; }
        Glyph *g = glyph_get(m, (uint32_t)cp);
        if (!g || !g->bm) { if (g) x += g->adv; continue; }
        for (int gy = 0; gy < g->h; gy++)
            for (int gx = 0; gx < g->w; gx++) {
                unsigned char a = g->bm[gy * g->w + gx];
                if (a) blend(dst, x + g->xoff + gx, y + f->ascent + g->yoff + gy, rgb, a);  /* y — верх строки, yoff — от базовой линии */
            }
        x += g->adv;
    }
    return x - start;
}

int font_draw_wrapped(const Font *f, SDL_Surface *dst, int x, int y, int max_w,
                      int max_lines, uint32_t rgb, const char *s)
{
    Font *m = (Font *)f;
    int lines = 0, cx = x;
    char word[256];

    while (*s && lines < max_lines) {
        /* собрать слово */
        int n = 0;
        while (*s && *s != ' ' && *s != '\n' && n < (int)sizeof word - 1) {
            int cp = next_cp(&s);
            /* UTF-8 обратно */
            if (cp < 0x80) word[n++] = (char)cp;
            else if (cp < 0x800) { word[n++] = (char)(0xC0 | (cp >> 6)); word[n++] = (char)(0x80 | (cp & 0x3F)); }
            else if (cp < 0x10000) { word[n++] = (char)(0xE0 | (cp >> 12)); word[n++] = (char)(0x80 | ((cp >> 6) & 0x3F)); word[n++] = (char)(0x80 | (cp & 0x3F)); }
            else if (cp <= 0x10FFFF) { word[n++] = (char)(0xF0 | (cp >> 18)); word[n++] = (char)(0x80 | ((cp >> 12) & 0x3F)); word[n++] = (char)(0x80 | ((cp >> 6) & 0x3F)); word[n++] = (char)(0x80 | (cp & 0x3F)); }
            if (n > (int)sizeof word - 5) break;
        }
        word[n] = 0;

        bool newline = false;
        if (*s == '\n') { newline = true; s++; }
        else if (*s == ' ') s++;

        int w = font_width(f, word);
        if (cx + w > x + max_w && cx > x) { cx = x; y += f->line_h; lines++; if (lines >= max_lines) break; }
        cx += font_draw(f, dst, cx, y, rgb, word);
        cx += font_width(f, " "); /* пробел — настоящей ширины из шрифта */
        if (newline) { cx = x; y += f->line_h; lines++; }
    }
    return y;
}

void font_free(Font *f)
{
    if (!f) return;
    for (int i = 0; i < CACHE_SLOTS; i++) {
        Glyph *g = f->cache[i];
        while (g) { Glyph *n = g->next; free(g->bm); free(g); g = n; }
    }
    free(f->data);
    free(f);
}
