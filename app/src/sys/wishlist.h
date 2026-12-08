#pragma once
#include <stdbool.h>
#include "app.h"

#define WISHLIST_MAX 512

void               wishlist_load(void);
void               wishlist_load_file(const char *path);
int                wishlist_count(void);
const CatalogItem *wishlist_get(int idx);
bool               wishlist_has(const CatalogItem *it);
/* Переключает наличие игры в списке: true — добавлена, false — удалена или некорректный элемент. */
bool               wishlist_toggle(const CatalogItem *it);
void               wishlist_remove_at(int idx);
void               wishlist_clear(void);
