/* Хостовые регрессионные тесты для исправленных багов. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bt/bencode.h"
#include "install/install.h"
#include "net/url.h"

void bt_ben_encode(const BenNode *n, BenBuf *b);

/* ---- заглушки окружения PS4 и VFS в памяти ---- */
static int g_fw_maj = 9, g_fw_min = 0;
static char g_fw_str_buf[16] = "9.00";
static const unsigned char *g_pkg_data;
static size_t g_pkg_len;
static bool g_base_exists = true;

int fw_major(void) { return g_fw_maj; }
int fw_minor(void) { return g_fw_min; }
const char *fw_str(void) {
    snprintf(g_fw_str_buf, sizeof g_fw_str_buf, "%d.%02d", g_fw_maj, g_fw_min);
    return g_fw_str_buf;
}
void log_printf(const char *f, ...) { (void)f; }
bool gh_enter(void) { return true; }
void gh_leave(void) {}
long long fs_size(const char *path) {
    if (g_base_exists && path && strstr(path, "/app.pkg")) return 1024;
    return -1;
}
int rpi_install(const char *pkg, void (*cb)(void *, int), void *ud, const char *done, long long size, const char *cid, const char *cat) { (void)cid; (void)cat;
    (void)pkg; (void)cb; (void)ud; (void)done; (void)size;
    return 0;
}
unsigned rpi_last_error(void) { return 0; }

typedef struct VfsFile { int dummy; } VfsFile;
static VfsFile g_vfile;
VfsFile *vfs_open(const char *path, int mode, char *err, int errsz) {
    (void)path; (void)mode; (void)err; (void)errsz;
    return g_pkg_data ? &g_vfile : NULL;
}
int vfs_pread(VfsFile *f, void *buf, int len, long long off) {
    (void)f;
    if (!g_pkg_data || off < 0 || (size_t)off >= g_pkg_len || len <= 0) return 0;
    size_t avail = g_pkg_len - (size_t)off;
    size_t n = (size_t)len < avail ? (size_t)len : avail;
    memcpy(buf, g_pkg_data + off, n);
    return (int)n;
}
long long vfs_size(const char *path) { (void)path; return (long long)g_pkg_len; }
void vfs_close(VfsFile *f) { (void)f; }

/* ---- построитель синтетического PKG + PARAM.SFO ---- */
static void put_le16(unsigned char *p, uint16_t v) { p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8); }
static void put_le32(unsigned char *p, uint32_t v) {
    p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8);
    p[2] = (unsigned char)(v >> 16); p[3] = (unsigned char)(v >> 24);
}
static void put_be32(unsigned char *p, uint32_t v) {
    p[0] = (unsigned char)(v >> 24); p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8); p[3] = (unsigned char)v;
}

static size_t build_pkg(unsigned char *out, const char *cat, const char *cid, const char *tid, uint32_t sys_ver)
{
    memset(out, 0, 2048);
    /* Заголовок PKG (\x7fCNT), таблица записей по смещению 0x40, 1 запись (id=0x1000 на offset=0x80) */
    memcpy(out, "\x7f" "CNT", 4);
    put_be32(out + 0x10, 1);
    put_be32(out + 0x18, 0x40);
    put_be32(out + 0x40 + 0, 0x1000);
    put_be32(out + 0x40 + 16, 0x80);
    put_be32(out + 0x40 + 20, 512);

    unsigned char *psf = out + 0x80;
    memcpy(psf, "\0PSF", 4);
    put_le32(psf + 4, 0x00000101);
    uint32_t key_off = 20 + 4 * 16; /* 84 */
    uint32_t data_off = 148;
    put_le32(psf + 8, key_off);
    put_le32(psf + 12, data_off);
    put_le32(psf + 16, 4);

    const char *keys[4] = { "CATEGORY", "CONTENT_ID", "SYSTEM_VER", "TITLE_ID" };
    uint16_t koff = 0;
    uint32_t doff = 0;
    for (int i = 0; i < 4; i++) {
        unsigned char *e = psf + 20 + i * 16;
        put_le16(e + 0, koff);
        size_t kl = strlen(keys[i]) + 1;
        memcpy(psf + key_off + koff, keys[i], kl);
        koff = (uint16_t)(koff + kl);

        if (i == 2) {
            put_le16(e + 2, 0x0404);
            put_le32(e + 4, 4);
            put_le32(e + 8, 4);
            put_le32(e + 12, doff);
            put_le32(psf + data_off + doff, sys_ver);
            doff += 4;
        } else {
            const char *val = i == 0 ? cat : i == 1 ? cid : tid;
            uint32_t vl = (uint32_t)strlen(val) + 1;
            put_le16(e + 2, 0x0204);
            put_le32(e + 4, vl);
            put_le32(e + 8, vl);
            put_le32(e + 12, doff);
            memcpy(psf + data_off + doff, val, vl);
            doff += vl;
        }
    }
    return 0x80 + data_off + doff;
}

static void test_sfo_and_bcd(void)
{
    unsigned char pkg[2048];
    char cid[64] = "", tid[16] = "", cat[8] = "";
    int sv = 0;

    /* 1. Проверка чтения SYSTEM_VER (0x0404) и BCD-прошивок 12.02 / 10.00 / 9.00 */
    g_pkg_len = build_pkg(pkg, "gp", "UP0000-CUSA12345_00-TESTGAME00000000", "CUSA12345", 0x12020000);
    g_pkg_data = pkg;
    assert(inst_pkg_info("mem.pkg", cid, sizeof cid, tid, sizeof tid, &sv, cat, sizeof cat));
    assert(!strcmp(cid, "UP0000-CUSA12345_00-TESTGAME00000000"));
    assert(!strcmp(tid, "CUSA12345"));
    assert(!strcmp(cat, "gp"));
    assert((uint32_t)sv == 0x12020000u);

    g_fw_maj = 12; g_fw_min = 2;
    assert(inst_install("mem.pkg", NULL, NULL) == 0);

    g_pkg_len = build_pkg(pkg, "gp", "UP0000-CUSA12345_00-TESTGAME00000000", "CUSA12345", 0x12500000);
    assert(inst_install("mem.pkg", NULL, NULL) == -2);

    g_fw_maj = 10; g_fw_min = 0;
    g_pkg_len = build_pkg(pkg, "gp", "UP0000-CUSA12345_00-TESTGAME00000000", "CUSA12345", 0x10000000);
    assert(inst_install("mem.pkg", NULL, NULL) == 0);
    g_pkg_len = build_pkg(pkg, "gp", "UP0000-CUSA12345_00-TESTGAME00000000", "CUSA12345", 0x10500000);
    assert(inst_install("mem.pkg", NULL, NULL) == -2);

    /* 2. На FW 9.00 базовая игра (gd) с 11.00 не отклоняется (возможен бэкпорт), а патч (gp) отклоняется */
    g_fw_maj = 9; g_fw_min = 0;
    g_pkg_len = build_pkg(pkg, "gd", "UP0000-CUSA12345_00-TESTGAME00000000", "CUSA12345", 0x11000000);
    assert(inst_install("mem.pkg", NULL, NULL) == 0);
    g_pkg_len = build_pkg(pkg, "gp", "UP0000-CUSA12345_00-TESTGAME00000000", "CUSA12345", 0x11000000);
    assert(inst_install("mem.pkg", NULL, NULL) == -2);

    /* 3. Битый PARAM.SFO с выходящими за границы смещениями */
    unsigned char bad_sfo[128];
    memset(bad_sfo, 0, sizeof bad_sfo);
    memcpy(bad_sfo, "\0PSF", 4);
    put_le32(bad_sfo + 8, 20 + 16);
    put_le32(bad_sfo + 12, 40);
    put_le32(bad_sfo + 16, 1);
    put_le16(bad_sfo + 20 + 0, 0x7fff);
    put_le16(bad_sfo + 20 + 2, 0x0204);
    put_le32(bad_sfo + 20 + 4, 0x1000);
    put_le32(bad_sfo + 20 + 12, 0x7fff);
    char out[32] = "";
    assert(!sfo_str(bad_sfo, sizeof bad_sfo, "TITLE", out, sizeof out));

    memset(pkg, 0, 512);
    memcpy(pkg, "\x7f" "CNT", 4);
    put_be32(pkg + 0x10, 1);
    put_be32(pkg + 0x18, 0x40);
    put_be32(pkg + 0x40, 0x1000);
    put_be32(pkg + 0x40 + 16, 0x80);
    put_be32(pkg + 0x40 + 20, 128);
    memcpy(pkg + 0x80, bad_sfo, sizeof bad_sfo);
    g_pkg_len = 256;
    assert(!inst_pkg_info("bad.pkg", cid, sizeof cid, tid, sizeof tid, &sv, cat, sizeof cat));
}

static void test_bencode(void)
{
    const char *sample = "d3:barli42e3:bazee";
    BenNode *root = ben_parse(sample, strlen(sample));
    assert(root && root->type == BEN_DICT);
    BenNode *bar = ben_dict_get(root, "bar");
    assert(bar && bar->type == BEN_LIST && bar->child && bar->child->type == BEN_INT && bar->child->num == 42);
    assert(bar->child->next && bar->child->next->type == BEN_STR && !strcmp(bar->child->next->str, "baz"));
    BenBuf b = { 0 };
    bt_ben_encode(root, &b);
    assert(b.buf && b.len == strlen(sample) && !memcmp(b.buf, sample, b.len));
    free(b.buf);
    ben_free(root);

    /* Глубокая вложенность (200 уровней > лимита 64) не должна ронять стек */
    char deep[512];
    memset(deep, 'l', 200);
    memset(deep + 200, 'e', 200);
    assert(ben_parse(deep, 400) == NULL);
}

static void test_url(void)
{
    char out[256];
    url_join("http://192.168.1.10:8080/a/b", "/c/d", out, sizeof out);
    assert(!strcmp(out, "http://192.168.1.10:8080/c/d"));

    url_join("http://example.com:80/a/b", "/c/d", out, sizeof out);
    assert(!strcmp(out, "http://example.com/c/d"));

    url_join("https://example.com:443/a/b", "/c/d", out, sizeof out);
    assert(!strcmp(out, "https://example.com/c/d"));

    url_join("https://example.com:8443/a/b", "/c/d", out, sizeof out);
    assert(!strcmp(out, "https://example.com:8443/c/d"));
}

/* Проверка логики UTF-8 обрезки из ui_clip_text() */
static void clip_utf8(const char *text, size_t max_bytes, char *buf, size_t buf_sz)
{
    size_t n = strlen(text);
    size_t cap = buf_sz - 4;
    if (max_bytes < cap) cap = max_bytes;
    if (n > cap) {
        n = cap;
        while (n > 0 && ((unsigned char)text[n] & 0xC0) == 0x80) n--;
    }
    memcpy(buf, text, n);
    buf[n] = 0;
    memcpy(buf + n, "…", 4);
}

static bool valid_utf8(const unsigned char *s)
{
    while (*s) {
        if (*s < 0x80) { s++; continue; }
        int len = (*s & 0xE0) == 0xC0 ? 2 : (*s & 0xF0) == 0xE0 ? 3 : (*s & 0xF8) == 0xF0 ? 4 : 0;
        if (!len) return false;
        for (int i = 1; i < len; i++) if ((s[i] & 0xC0) != 0x80) return false;
        s += len;
    }
    return true;
}

static void test_utf8_clip(void)
{
    char buf[256], big[400];
    memset(buf, 0xAA, sizeof buf);
    /* Строка из 150 русских букв (300 байт) */
    for (int i = 0; i < 150; i++) { big[i * 2] = (char)0xD0; big[i * 2 + 1] = (char)0x90; }
    big[300] = 0;
    clip_utf8(big, 300, buf, sizeof buf);
    assert(valid_utf8((unsigned char *)buf));
    assert(strlen(buf) < sizeof buf);

    for (size_t cut = 1; cut < 20; cut++) {
        clip_utf8("Привет, мир! Тест обрезки.", cut, buf, sizeof buf);
        assert(valid_utf8((unsigned char *)buf));
    }
}

int main(void)
{
    test_sfo_and_bcd();
    test_bencode();
    test_url();
    test_utf8_clip();
    puts("bugs ok");
    return 0;
}
