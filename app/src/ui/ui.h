#pragma once
#include <SDL.h>
#include <stdint.h>
#include <stdbool.h>
#include "app.h"
#include "ui/font.h"

#define SIDEBAR_W   320
#define HEADER_H    96
#define FOOTER_H    76
#define ROW_H       116

extern Font *g_font;
extern Font *g_font_big;
extern Font *g_font_small;

bool ui_init(SDL_Surface *fb);
void ui_draw(void);
bool ui_save_bmp(const char *path);
void ui_draw_screen(void);
bool screens_fullscreen(void);   /* открыт скриншот — без сайдбара */

void ui_fill(SDL_Rect r, uint32_t rgb);
void ui_fill_a(SDL_Rect r, uint32_t rgb, int alpha);
void ui_border(SDL_Rect r, uint32_t rgb);
void ui_text(int x, int y, uint32_t rgb, const char *text);
void ui_text_f(Font *f, int x, int y, uint32_t rgb, const char *text);
void ui_textf(int x, int y, uint32_t rgb, const char *fmt, ...);
void ui_text_right(int right, int y, uint32_t rgb, const char *text);
void ui_text_center(int cx, int y, uint32_t rgb, const char *text);
void ui_textf_center(int cx, int y, uint32_t rgb, const char *fmt, ...);
void ui_clip_text(int x, int y, int max_w, uint32_t rgb, const char *text);
void ui_text_wrapped(Font *f, int x, int y, int max_w, int max_lines, uint32_t rgb, const char *text);

void ui_header(const char *title, const char *sub);
void ui_footer(const char *hint);
void ui_sidebar(void);
void ui_status_bar(void);
void ui_spinner(int cx, int cy, uint32_t rgb);

void ui_cover_placeholder(SDL_Rect r, const char *title);
SDL_Surface *ui_image(const char *url);
void ui_cache_path(const char *url, char *out, int sz);
void ui_blit_scaled(SDL_Surface *src, SDL_Rect dst);

/* Современные элементы: скругления, метки, прогресс, обложки с кешем масштаба. */
void ui_round(SDL_Rect r, int rad, uint32_t rgb);
void ui_round_outline(SDL_Rect r, int rad, int t, uint32_t rgb, uint32_t inner);
int  ui_chip(int x, int y, const char *text, uint32_t bg, uint32_t fg);   /* -> ширина */
void ui_progress(SDL_Rect r, float frac, uint32_t fg, uint32_t bg);
bool ui_cover(const char *url, SDL_Rect dst, int radius, uint32_t bg);   /* false — ещё не скачана */
