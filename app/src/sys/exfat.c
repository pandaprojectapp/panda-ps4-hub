/* Форматирование диска в exFAT: таблица MBR с одним разделом (тип 0x07) + том exFAT в нём.
   Ничего не знает об устройствах: пишет секторы через колбэк, поэтому один и тот же код
   форматирует флешку на консоли и файл-образ в тесте на Mac (проверка fsck_exfat). */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "sys/exfat.h"

#define SEC 512u

static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static void put64(uint8_t *p, uint64_t v) { for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i)); }

/* Контрольная сумма exFAT: сдвиг вправо с переносом младшего бита + байт. */
static uint32_t csum_add(uint32_t c, uint8_t b) { return ((c & 1) ? 0x80000000u : 0) + (c >> 1) + b; }

/* Таблица заглавных букв: латиница, Latin-1, кириллица; остальное — как есть. */
static uint16_t upcase(uint32_t c)
{
    if (c >= 'a' && c <= 'z') return (uint16_t)(c - 32);
    if (c >= 0xE0 && c <= 0xFE && c != 0xF7) return (uint16_t)(c - 32);
    if (c == 0xFF) return 0x178;
    if (c >= 0x430 && c <= 0x44F) return (uint16_t)(c - 32);
    if (c >= 0x450 && c <= 0x45F) return (uint16_t)(c - 80);
    return (uint16_t)c;
}

typedef struct {
    ExfatWrite wr;
    void *ctx;
    int err;
} W;

static void wr(W *w, uint64_t sector, const void *buf, uint32_t n)
{
    if (!w->err && w->wr(w->ctx, sector, buf, n) != 0) w->err = 1;
}

/* Пишет count нулевых секторов, начиная с sector. */
static void wr_zero(W *w, uint64_t sector, uint64_t count, uint8_t *zbuf, uint32_t zsec)
{
    while (count && !w->err) {
        uint32_t n = count < zsec ? (uint32_t)count : zsec;
        wr(w, sector, zbuf, n);
        sector += n;
        count -= n;
    }
}

int exfat_format(uint64_t total_sectors, const char *label, uint32_t serial,
                 ExfatWrite write, void *ctx, ExfatProgress progress, void *pctx)
{
    const uint64_t part_start = 2048;   /* раздел с 1 МБ — выравнивание для флеш-памяти */
    if (total_sectors < part_start + 65536) return -1;          /* меньше ~33 МБ — не форматируем */
    if (total_sectors > 0xFFFFFFFFull) return -2;               /* MBR: до 2 ТБ */

    W w = { write, ctx, 0 };
    const uint32_t zsec = 256;                                  /* по 128 КБ нулей за запись */
    uint8_t *zbuf = calloc(zsec, SEC);
    uint8_t *s = calloc(1, SEC);
    if (!zbuf || !s) { free(zbuf); free(s); return -3; }

    uint64_t vol = total_sectors - part_start;                  /* длина тома в секторах */
    uint64_t bytes = vol * SEC;
    uint32_t spc_shift = bytes <= (256ull << 20) ? 3 : bytes <= (32ull << 30) ? 6 : 8;   /* 4K / 32K / 128K */
    uint32_t spc = 1u << spc_shift, csize = spc * SEC;

    /* Раскладка: загрузочные области 0..23, FAT с 2048, куча кластеров выровнена по 2048. */
    uint32_t fat_off = 2048, fat_len = 0, heap_off = 0, clusters = 0;
    for (int it = 0; it < 4; it++) {
        heap_off = (uint32_t)(((uint64_t)fat_off + fat_len + 2047) / 2048 * 2048);
        clusters = (uint32_t)((vol - heap_off) / spc);
        fat_len = (uint32_t)(((uint64_t)(clusters + 2) * 4 + SEC - 1) / SEC);
    }
    heap_off = (uint32_t)(((uint64_t)fat_off + fat_len + 2047) / 2048 * 2048);
    clusters = (uint32_t)((vol - heap_off) / spc);

    /* Служебные объекты в начале кучи: битовая карта, таблица заглавных, корневой каталог. */
    uint32_t bmp_bytes = (clusters + 7) / 8;
    uint32_t bmp_cl = (bmp_bytes + csize - 1) / csize;
    uint32_t up_bytes = 65536 * 2;
    uint32_t up_cl = (up_bytes + csize - 1) / csize;
    uint32_t bmp_first = 2, up_first = bmp_first + bmp_cl, root_first = up_first + up_cl;
    uint32_t used = bmp_cl + up_cl + 1;

    /* --- MBR устройства: один раздел exFAT; старые GPT-заголовки стираем --- */
    memset(s, 0, SEC);
    uint8_t *pe = s + 446;
    pe[0] = 0x00;
    pe[1] = 0xFE; pe[2] = 0xFF; pe[3] = 0xFF;                   /* CHS не используется */
    pe[4] = 0x07;                                               /* exFAT / NTFS */
    pe[5] = 0xFE; pe[6] = 0xFF; pe[7] = 0xFF;
    put32(pe + 8, (uint32_t)part_start);
    put32(pe + 12, (uint32_t)vol);
    s[510] = 0x55; s[511] = 0xAA;
    wr(&w, 0, s, 1);
    wr_zero(&w, 1, part_start - 1, zbuf, zsec);                 /* в т.ч. GPT в секторах 1..33 */
    wr_zero(&w, total_sectors - 34, 34, zbuf, zsec);            /* запасной GPT в конце */

    /* --- загрузочная область тома (основная + копия) --- */
    uint8_t *boot = calloc(12, SEC);
    if (!boot) { free(zbuf); free(s); return -3; }
    uint8_t *b = boot;
    b[0] = 0xEB; b[1] = 0x76; b[2] = 0x90;
    memcpy(b + 3, "EXFAT   ", 8);
    put64(b + 64, part_start);
    put64(b + 72, vol);
    put32(b + 80, fat_off);
    put32(b + 84, fat_len);
    put32(b + 88, heap_off);
    put32(b + 92, clusters);
    put32(b + 96, root_first);
    put32(b + 100, serial);
    put16(b + 104, 0x0100);                                     /* ревизия 1.00 */
    put16(b + 106, 0);                                          /* VolumeFlags */
    b[108] = 9;                                                 /* 512 байт/сектор */
    b[109] = (uint8_t)spc_shift;
    b[110] = 1;                                                 /* одна FAT */
    b[111] = 0x80;
    b[112] = 0;                                                 /* процент занятости */
    memset(b + 120, 0xF4, 390);                                 /* загрузочного кода нет: hlt */
    b[510] = 0x55; b[511] = 0xAA;
    for (int i = 1; i <= 8; i++) { boot[i * SEC + 510] = 0x55; boot[i * SEC + 511] = 0xAA; }   /* расширенные */
    uint32_t c = 0;
    for (uint32_t i = 0; i < 11 * SEC; i++) {
        if (i == 106 || i == 107 || i == 112) continue;
        c = csum_add(c, boot[i]);
    }
    for (uint32_t i = 0; i < SEC; i += 4) put32(boot + 11 * SEC + i, c);
    wr(&w, part_start, boot, 12);
    wr(&w, part_start + 12, boot, 12);
    free(boot);
    wr_zero(&w, part_start + 24, fat_off - 24, zbuf, zsec);

    /* --- FAT: цепочки служебных объектов, остальное — свободно (нули) --- */
    uint64_t fat_bytes = (uint64_t)fat_len * SEC;
    uint32_t head_entries = 2 + used;
    uint32_t head_sec = (uint32_t)(((uint64_t)head_entries * 4 + SEC - 1) / SEC);
    uint8_t *fat = calloc(head_sec, SEC);
    if (!fat) { free(zbuf); free(s); return -3; }
    put32(fat + 0, 0xFFFFFFF8);
    put32(fat + 4, 0xFFFFFFFF);
    uint32_t firsts[3] = { bmp_first, up_first, root_first }, lens[3] = { bmp_cl, up_cl, 1 };
    for (int o = 0; o < 3; o++)
        for (uint32_t k = 0; k < lens[o]; k++) {
            uint32_t cl = firsts[o] + k;
            put32(fat + cl * 4, k + 1 < lens[o] ? cl + 1 : 0xFFFFFFFF);
        }
    wr(&w, part_start + fat_off, fat, head_sec);
    free(fat);
    if (fat_bytes > (uint64_t)head_sec * SEC)
        wr_zero(&w, part_start + fat_off + head_sec, fat_len - head_sec, zbuf, zsec);
    wr_zero(&w, part_start + fat_off + fat_len, heap_off - fat_off - fat_len, zbuf, zsec);
    if (progress) progress(pctx, 40);

    /* --- битовая карта кластеров --- */
    uint8_t *bmp = calloc(bmp_cl, csize);
    if (!bmp) { free(zbuf); free(s); return -3; }
    for (uint32_t i = 0; i < used; i++) bmp[i / 8] |= (uint8_t)(1u << (i % 8));
    wr(&w, part_start + heap_off + (uint64_t)(bmp_first - 2) * spc, bmp, bmp_cl * spc);
    free(bmp);
    if (progress) progress(pctx, 60);

    /* --- таблица заглавных букв и её контрольная сумма --- */
    uint8_t *up = calloc(up_cl, csize);
    if (!up) { free(zbuf); free(s); return -3; }
    uint32_t up_sum = 0;
    for (uint32_t i = 0; i < 65536; i++) {
        put16(up + i * 2, upcase(i));
        up_sum = csum_add(csum_add(up_sum, up[i * 2]), up[i * 2 + 1]);
    }
    wr(&w, part_start + heap_off + (uint64_t)(up_first - 2) * spc, up, up_cl * spc);
    free(up);
    if (progress) progress(pctx, 80);

    /* --- корневой каталог: метка тома, битовая карта, таблица заглавных --- */
    uint8_t *root = calloc(1, csize);
    if (!root) { free(zbuf); free(s); return -3; }
    uint8_t *e = root;
    e[0] = 0x83;
    int n = 0;
    for (; label && label[n] && n < 11; n++) put16(e + 2 + n * 2, (uint8_t)label[n]);
    e[1] = (uint8_t)n;
    e += 32;
    e[0] = 0x81;
    put32(e + 20, bmp_first);
    put64(e + 24, bmp_bytes);
    e += 32;
    e[0] = 0x82;
    put32(e + 4, up_sum);
    put32(e + 20, up_first);
    put64(e + 24, up_bytes);
    wr(&w, part_start + heap_off + (uint64_t)(root_first - 2) * spc, root, spc);
    free(root);

    free(zbuf);
    free(s);
    if (progress) progress(pctx, 100);
    return w.err ? -4 : 0;
}
