#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <orbis/libkernel.h>

#include "sys/fw.h"
#include "sys/log.h"

static int s_major = -1;
static int s_minor;
static char s_str[16] = "?";

void fw_detect(void)
{
    OrbisKernelSwVersion v;
    memset(&v, 0, sizeof v);
    v.Size = sizeof v;
    if (sceKernelGetSystemSwVersion(&v) == 0) {
        /* версия в BCD: 12.02 приходит как 0x1202xxxx — байт 0x12 это «12», а не 18 */
        unsigned hi = (v.Version >> 24) & 0xff, lo = (v.Version >> 16) & 0xff;
        s_major = (int)((hi >> 4) * 10 + (hi & 0xf));
        s_minor = (int)((lo >> 4) * 10 + (lo & 0xf));
    }
    if (s_major < 0) { s_major = 0; s_minor = 0; }
    snprintf(s_str, sizeof s_str, "%d.%02d", s_major, s_minor);
    log_printf("firmware %s (raw %s)", s_str, v.VersionString);
}

int fw_major(void) { return s_major; }
int fw_minor(void) { return s_minor; }
const char *fw_str(void) { return s_str; }

int fw_parse(const char *s)
{
    if (!s) return -1;
    int major = 0, minor = 0;
    const char *p = s;
    if (*p < '0' || *p > '9') return -1;
    while (*p >= '0' && *p <= '9') major = major * 10 + (*p++ - '0');
    if (*p == '.') {
        p++;
        if ((p[0] == 'x' || p[0] == 'X') && (p[1] == 'x' || p[1] == 'X'))
            return major * 100 + 99;
        while (*p >= '0' && *p <= '9') minor = minor * 10 + (*p++ - '0');
    }
    return major * 100 + minor;
}

/* "5.05-6.72-7.xx": нижняя и верхняя граница; xx = вся ветка. */
bool fw_range_supports(const char *range, int fw100)
{
    if (!range || !*range) return true;
    int lo = -1, hi = -1;
    const char *p = range;
    while (*p) {
        while (*p && (*p < '0' || *p > '9') && *p != 'x' && *p != 'X') p++;
        if (!*p) break;
        /* прошивка — только «9.00» / «7.xx» с мажором до 15; «[FR_122]» и т.п. — не версия */
        const char *dot = p;
        while (*dot >= '0' && *dot <= '9') dot++;
        bool frac = *dot == '.' && ((dot[1] >= '0' && dot[1] <= '9') || dot[1] == 'x' || dot[1] == 'X');   /* «TKJ13.CyB1K» — не прошивка */
        int v = (frac && dot - p <= 2) ? fw_parse(p) : -1;
        if (v > 1599) v = -1;
        if (*dot != '.' && (dot - p == 3 || dot - p == 4)) {   /* «FW900», «BACKPORT505», «505_672», «[1250]» */
            v = atoi(p);
            if (v < 400 || v > 1599) v = -1;   /* «FR_122», «NRG12» — не прошивка */
        }
        if (v >= 0) {
            if (lo < 0 || v < lo) lo = v;
            if (hi < 0 || v > hi) hi = v;
        }
        while (*p && ((*p >= '0' && *p <= '9') || *p == '.' || *p == 'x' || *p == 'X')) p++;
    }
    if (lo < 0) return true;
    (void)hi;
    return fw100 >= lo;   /* PKG под прошивку X идёт на любой прошивке не ниже X */
}
