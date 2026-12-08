#pragma once
#include <stdint.h>

/* Записать n секторов по 512 байт начиная с sector; 0 — успех. */
typedef int (*ExfatWrite)(void *ctx, uint64_t sector, const void *buf, uint32_t n);
typedef void (*ExfatProgress)(void *ctx, int pct);

/* Стирает диск целиком: MBR с одним разделом exFAT на весь объём. 0 — успех. */
int exfat_format(uint64_t total_sectors, const char *label, uint32_t serial,
                 ExfatWrite write, void *ctx, ExfatProgress progress, void *pctx);
