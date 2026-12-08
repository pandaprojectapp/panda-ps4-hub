#pragma once
#include <SDL.h>
#include <stdint.h>

typedef struct Font Font;

/* size — высота в пикселях (примерно) */
Font *font_open(const char *path, float size);
int   font_line_height(const Font *f);
int   font_width(const Font *f, const char *utf8);
int   font_measure(const Font *f, const char *utf8, int max_w); /* высота блока */

/* Возвращает ширину нарисованного. */
int   font_draw(const Font *f, SDL_Surface *dst, int x, int y, uint32_t rgb, const char *utf8);
int   font_draw_wrapped(const Font *f, SDL_Surface *dst, int x, int y, int max_w,
                        int max_lines, uint32_t rgb, const char *utf8);
void  font_free(Font *f);
