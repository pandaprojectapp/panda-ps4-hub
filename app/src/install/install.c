#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdint.h>
#include <stdbool.h>
#include <strings.h>
#include <sys/stat.h>

#include <orbis/libkernel.h>
#include "net/rpi.h"

#include "install/install.h"
#include "sys/fw.h"
#include "sys/log.h"
#include "sys/fs.h"
#include "sys/vfs.h"
#include "sys/goldhen.h"

int inst_init(void)
{
    return 0;   /* установка идёт через RPI-демон */
}

static uint32_t le32(const unsigned char *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t be32(const unsigned char *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

/* Строковое поле PARAM.SFO; psf указывает на «\0PSF», avail — байт после него. */
bool sfo_str(const unsigned char *psf, size_t avail, const char *want, char *out, int out_sz)
{
    if (avail < 20 || memcmp(psf, "\0PSF", 4)) return false;
    uint32_t key_off = le32(psf + 8), data_off = le32(psf + 12), count = le32(psf + 16);
    for (uint32_t i = 0; i < count && 20 + (size_t)(i + 1) * 16 <= avail; i++) {
        const unsigned char *e = psf + 20 + i * 16;
        uint16_t koff = (uint16_t)(e[0] | e[1] << 8);
        uint16_t fmt  = (uint16_t)(e[2] | e[3] << 8);
        uint32_t len  = le32(e + 4);
        uint32_t doff = le32(e + 12);
        if ((size_t)key_off + koff >= avail || (size_t)data_off + doff > avail ||
            len > avail - ((size_t)data_off + doff) || fmt != 0x0204) continue;
        const char *key = (const char *)psf + key_off + koff;
        if (!memchr(key, 0, avail - ((size_t)key_off + koff))) continue;
        if (strcmp(key, want)) continue;
        if (len >= (uint32_t)out_sz) len = (uint32_t)out_sz - 1;
        memcpy(out, psf + data_off + doff, len);
        out[len] = 0;
        return true;
    }
    return false;
}

bool inst_pkg_info(const char *pkg, char *content_id, int cid_sz, char *title_id, int tid_sz, int *sys_ver,
                   char *category, int cat_sz)
{
    VfsFile *f = vfs_open(pkg, VFS_READ, NULL, 0);   /* PKG может лежать и на сетевом хранилище */
    if (!f) return false;
    /* param.sfo — запись 0x1000 в таблице PKG (big-endian): у больших игр он дальше первых сотен КБ */
    unsigned char h[32], e[32];
    uint32_t sfo_off = 0, sfo_len = 0;
    if (vfs_pread(f, h, sizeof h, 0) == sizeof h && !memcmp(h, "\x7f" "CNT", 4)) {
        uint32_t n = be32(h + 0x10), tab = be32(h + 0x18);
        for (uint32_t i = 0; i < n && i < 4096 && !sfo_len; i++)
            if (vfs_pread(f, e, 32, (long long)tab + (long long)i * 32) == 32 && be32(e) == 0x1000)
                { sfo_off = be32(e + 16); sfo_len = be32(e + 20); }
    }
    size_t cap = sfo_len && sfo_len <= 1024 * 1024 ? sfo_len : 512 * 1024;
    unsigned char *buf = malloc(cap);
    size_t got = 0;
    if (buf) { int g = vfs_pread(f, buf, (int)cap, sfo_off); got = g > 0 ? (size_t)g : 0; }
    vfs_close(f);
    if (got < 64) { free(buf); return false; }

    const unsigned char *psf = NULL;
    for (size_t i = 0; i + 4 <= got; i++)
        if (!memcmp(buf + i, "\0PSF", 4)) { psf = buf + i; break; }
    if (!psf) { free(buf); return false; }

    size_t avail = got - (size_t)(psf - buf);
    if (avail < 20) { free(buf); return false; }
    uint32_t key_off = le32(psf + 8), data_off = le32(psf + 12), count = le32(psf + 16);
    const unsigned char *kbase = psf + key_off, *dbase = psf + data_off;
    bool have_cid = false, have_tid = false;

    for (uint32_t i = 0; i < count && 20 + (size_t)(i + 1) * 16 <= avail; i++) {
        const unsigned char *e = psf + 20 + i * 16;
        uint16_t koff = (uint16_t)(e[0] | e[1] << 8);
        uint16_t fmt  = (uint16_t)(e[2] | e[3] << 8);
        uint32_t len  = le32(e + 4);
        uint32_t doff = le32(e + 12);
        if ((size_t)key_off + koff >= avail || (size_t)data_off + doff > avail ||
            len > avail - ((size_t)data_off + doff)) continue;
        const char *key = (const char *)kbase + koff;
        if (!memchr(key, 0, avail - ((size_t)key_off + koff))) continue;
        if (fmt == 0x0404) {
            if (!strcmp(key, "SYSTEM_VER") && len == 4 && sys_ver)
                *sys_ver = (int)le32(dbase + doff);
            continue;
        }
        if (fmt != 0x0204) continue;
        if (!strcmp(key, "CONTENT_ID") && len < (uint32_t)cid_sz) {
            memcpy(content_id, dbase + doff, len);
            content_id[len] = 0;
            have_cid = true;
        } else if (!strcmp(key, "TITLE_ID") && len < (uint32_t)tid_sz) {
            memcpy(title_id, dbase + doff, len);
            title_id[len] = 0;
            have_tid = true;
        } else if (!strcmp(key, "CATEGORY") && category && len < (uint32_t)cat_sz) {
            memcpy(category, dbase + doff, len);
            category[len] = 0;
        }
    }
    free(buf);
    return have_cid && have_tid;
}

static char s_tid[16];   /* для текста ошибки: какой игры нет / какая прошивка нужна */
static int  s_need_fw;
static int bcd_fw(uint32_t v)
{
    unsigned hi = (v >> 24) & 0xff, lo = (v >> 16) & 0xff;
    if ((hi >> 4) > 9 || (hi & 0xf) > 9 || (lo >> 4) > 9 || (lo & 0xf) > 9) return 0;
    return (int)((hi >> 4) * 10 + (hi & 0xf)) * 100 + (int)((lo >> 4) * 10 + (lo & 0xf));
}

static void *aiu(const char *sym);

int inst_install(const char *pkg, InstProgress cb, void *ud)
{
    char cid[64] = "", tid[16] = "", cat[8] = "";
    int sys_ver = 0;
    if (!inst_pkg_info(pkg, cid, sizeof cid, tid, sizeof tid, &sys_ver, cat, sizeof cat)) {
        log_printf("bad pkg %s", pkg);
        return -1;
    }
    if (sys_ver) {
        int need = bcd_fw((uint32_t)sys_ver);
        int fw_cur = fw_major() * 100 + fw_minor();
        if (need > fw_cur && fw_cur > 0) {
            if (!strncmp(cat, "gp", 2)) {
                log_printf("pkg %s needs fw %d.%02d, have %s", tid, need / 100, need % 100, fw_str());
                s_need_fw = need;
                return -2;
            }
            log_printf("pkg %s (%s) sys_ver %d.%02d > fw %s — продолжаем (возможен бэкпорт)",
                       tid, cat, need / 100, need % 100, fw_str());
        }
    }

    /* Куда система положит пакет после установки — по нему узнаём, что всё готово:
       RPI не отдаёт прогресс таких задач (get_task_progress сразу отвечает fail). */
    char done[256];
    if (!strncmp(cat, "gp", 2)) snprintf(done, sizeof done, "/user/patch/%s/patch.pkg", tid);
    else if (!strncmp(cat, "ac", 2) && strlen(cid) > 20) snprintf(done, sizeof done, "/user/addcont/%s/%s/ac.pkg", tid, cid + 20);
    else snprintf(done, sizeof done, "/user/app/%s/app.pkg", tid);
    long long size = vfs_size(pkg);

    /* Патч без игры система скачает и навсегда оставит в очереди «Загрузки» — и потом не примет
       этот же патч снова (0x80990015). Поэтому без установленной игры патч не отправляем. */
    if (!strncmp(cat, "gp", 2) || !strncmp(cat, "ac", 2)) {
        char base[96], ext[112];
        snprintf(base, sizeof base, "/user/app/%s/app.pkg", tid);
        snprintf(ext, sizeof ext, "/mnt/ext0%s", base);   /* игра на расширенном хранилище */
        long long have = -1;
        bool looked = gh_enter();
        if (looked) { have = fs_size(base); if (have < 0) have = fs_size(ext); gh_leave(); }
        else log_printf("install %s: не проверить, стоит ли игра (GoldHEN SDK) — ставим как есть", tid);
        if (looked && have < 0) {
            log_printf("install %s: нет базовой игры %s", tid, base);
            snprintf(s_tid, sizeof s_tid, "%s", tid);
            return -3;
        }
    }

    /* Игры — задачей BGFT (с консоли и USB — прямо из файла, с NAS — через RPI по HTTP): прямой AppInstallPkg не обновляет задачу PlayGo, и запуск потом
       падает с «Mismatched Package Digest» (0x80990091). */
    log_printf("install %s [%s] (%s) via RPI -> %s", tid, cat, pkg, done);
    aiu("sceAppInstUtilInitialize");   /* BGFT-задача «из файла» без инициализированного AppInstUtil не регистрируется */
    int rc = rpi_install(pkg, cb, ud, done, size, cid, cat);
    if (rc != 0) log_printf("rpi install rc=%d", rc);
    return rc;
}

/* ---- выбор файлов ---- */

/* «Update1.12», «Patch1.01», «Game1.00» — версия сразу после слова */
static bool after_word(const char *name, const char *c)
{
    static const char *const W[] = { "update", "patch", "game", "upd", "ver", "version" };
    for (size_t k = 0; k < sizeof W / sizeof *W; k++) {
        size_t n = strlen(W[k]);
        if ((size_t)(c - name) >= n && !strncasecmp(c - n, W[k], n)) return true;
    }
    return false;
}

/* Версия из имени файла: «_v1.00_[5.05]», «- 1.01 Fix.pkg», «v2.08». Цифры внутри [...] —
   диапазон прошивок, их пропускаем. Возвращает 100 для 1.00, -1 если версии нет. */
static int get_version(const char *path)
{
    const char *name = strrchr(path, '/');
    name = name ? name + 1 : path;
    /* имя по content id: «…-A0101-V0100…» — A — версия приложения 01.01 */
    for (const char *c = name; (c = strchr(c, 'A')); c++) {
        if (c == name || (c[-1] != '-' && c[-1] != '_')) continue;
        int a = 0, k = 1;
        for (; k < 5 && c[k] >= '0' && c[k] <= '9'; k++) a = a * 10 + (c[k] - '0');
        if (k != 5) continue;
        if (c[5] == '-' && c[6] == 'V') return a;   /* «-A0101-V0100» */
        if (c[1] == '0' && (c[5] == '_' || c[5] == '-' || c[5] == '.')) return a;   /* «_A0101_505», «-A0101-RUS» */
    }
    int depth = 0;
    for (const char *c = name; *c; c++) {
        if (*c == '[') depth++;
        else if (*c == ']' && depth) depth--;
        if (depth || *c < '0' || *c > '9') continue;
        if (c > name && ((c[-1] >= '0' && c[-1] <= '9') || c[-1] == '.')) continue;
        if (c > name && ((c[-1] >= 'a' && c[-1] <= 'z') || (c[-1] >= 'A' && c[-1] <= 'Z')) &&
            c[-1] != 'v' && c[-1] != 'V' && !after_word(name, c)) continue;   /* CUSA06510 и т.п. */
        const char *d = c;
        int a = 0, n = 0;
        while (*d >= '0' && *d <= '9' && n < 3) { a = a * 10 + (*d - '0'); d++; n++; }
        bool us = *d == '_' && c > name && (c[-1] == 'v' || c[-1] == 'V');   /* «UPD_v1_08» */
        if ((*d != '.' && !us) || !(d[1] >= '0' && d[1] <= '9') || !(d[2] >= '0' && d[2] <= '9') ||
            (d[3] >= '0' && d[3] <= '9')) continue;
        return a * 100 + (d[1] - '0') * 10 + (d[2] - '0');
    }
    const char *bv = strstr(name, "[v");   /* «[Patch] [v01.01]» — версия в скобках */
    if (bv && bv[2] >= '0' && bv[2] <= '9') {
        int a = atoi(bv + 2);
        const char *d = strchr(bv, '.');
        if (d && d[1] >= '0' && d[1] <= '9' && d[2] >= '0' && d[2] <= '9') return a * 100 + (d[1] - '0') * 10 + (d[2] - '0');
    }
    return -1;
}

static bool get_range(const char *name, char *out, int sz)
{
    const char *lb = strrchr(name, '[');
    const char *rb = strrchr(name, ']');
    if (!lb || !rb || rb < lb) return false;
    size_t n = (size_t)(rb - lb - 1);
    if (n >= (size_t)sz) n = (size_t)sz - 1;
    memcpy(out, lb + 1, n);
    out[n] = 0;
    return true;
}

static bool has_ci(const char *s, const char *w)   /* поиск без учёта регистра (ASCII) */
{
    size_t n = strlen(w);
    for (; *s; s++) if (!strncasecmp(s, w, n)) return true;
    return false;
}
static bool is_backport(const char *name) { return has_ci(name, "BACKPORT"); }
/* DLC: «DLC» или «-A0000-V» (A0000 — доп. контент) в имени файла или в папках внутри раздачи.
   Корневую папку раздачи не смотрим: «Game + DLC» / «Incl.DLC» — там и сама игра. */
static bool is_dlc(const char *path)
{
    const char *top = strchr(path, '/');
    return has_ci(top ? top + 1 : path, "DLC") || has_ci(path, "-A0000-V");
}

/* Неофициальная озвучка вшита в патч: «…A0107-V0107__RUS_V_GamesVoice__BP.pkg».
   shortcut: знаем только подпись RUS_V_ (так их называют на love-games), другие — когда встретятся */
#define VOICE_MARK "RUS_V_"
void inst_voice_copy(const char *p, char *out, int sz)
{
    int n = 0;
    while (n < sz - 1 && p[n] && p[n] != '.' && !(p[n] == '_' && p[n + 1] == '_')) { out[n] = p[n]; n++; }
    out[n] = 0;
}

/* Признаки по имени файла (без папок). */
static const char *base_name(const char *p) { const char *s = strrchr(p, '/'); return s ? s + 1 : p; }
static bool is_info_fix(const char *nm)   /* «Fix Game Info», «OptionalFix» — служебные мелочи, не игра и не нужный патч */
{
    return has_ci(nm, "GAME INFO") || has_ci(nm, "FIX INFO") || has_ci(nm, "VERSION FIX") || has_ci(nm, "FIX VERSION") || has_ci(nm, "OPTIONALFIX");
}
static bool is_full(const char *nm)   /* полная игра с версией в имени: «- 1.04 Game», «FULLGAME», «Game_Full», «Repack» */
{
    if (is_info_fix(nm)) return false;
    if (has_ci(nm, "[GAME]") || has_ci(nm, "_GAME_") || has_ci(nm, "FULLGAME") || has_ci(nm, "FULL_GAME") || has_ci(nm, "GAME_FULL") || has_ci(nm, "BASEGAME")) return true;
    if (has_ci(nm, "REPACK")) return !has_ci(nm, "PATCH") && !has_ci(nm, "UPDATE");   /* «1.06.PATCH.REPACK» — патч */
    for (const char *g = nm; *g; g++) {   /* «- 1.04 Game», « GAME [11.00]», «_Game1.00» (не «_Game.of.Crone» — это DLC) */
        if ((*g != ' ' && *g != '_') || strncasecmp(g + 1, "game", 4)) continue;
        char e = g[5];
        if (*g == ' ' ? (e == '.' || e == ' ' || e == '_') : (e >= '0' && e <= '9')) return true;
    }
    return false;
}
static bool is_update(const char *nm) { return has_ci(nm, "UPDATE") || has_ci(nm, "PATCH") || is_info_fix(nm); }

typedef struct { int i, v; bool bp, vo, rus, full, mark, upd, ok, fix, tagged, hasv; uint64_t sz; char cusa[10]; } PlanFile;

static void cusa_of(const char *path, char *out)   /* последний «CUSA12345» в пути, "" если нет */
{
    out[0] = 0;
    for (const char *c = path; (c = strstr(c, "CUSA")); c++) {
        int k = 4;
        while (k < 9 && c[k] >= '0' && c[k] <= '9') k++;
        if (k == 9) { memcpy(out, c, 9); out[9] = 0; }
    }
}

/* a лучше b как база: оригинал раньше бэкпорта, русская раньше прочих, младшая версия, больший файл
   (рядом бывают служебные PKG на 1 МБ — Fusion) */
static bool better_base(const PlanFile *a, const PlanFile *b)
{
    if (a->bp != b->bp) return !a->bp;
    if (a->mark != b->mark) return a->mark;   /* «Game» в имени — точно игра, а не русификатор без версии */
    /* русская — если это та же игра, а не мелкий русификатор без версии рядом с ней */
    if (a->rus != b->rus && a->sz >= b->sz / 4 && b->sz >= a->sz / 4) return a->rus;
    if (a->sz && b->sz && (a->sz > b->sz * 10 || b->sz > a->sz * 10)) return a->sz > b->sz;   /* 10 МБ «_Rus» рядом с игрой — не игра */
    if (a->v != b->v) return a->v < b->v;
    return a->sz > b->sz;
}
/* a лучше b как патч: новее; выбранная озвучка; русский; не «Fix Game Info»;
   если оригинал явно совместим по тегу прошивки — он предпочтительнее бэкпорта, иначе бэкпорт надёжнее */
static bool better_patch(const PlanFile *a, const PlanFile *b)
{
    if (a->v != b->v) return a->v > b->v;
    if (a->vo != b->vo) return a->vo;
    if (a->rus != b->rus) return a->rus;
    if (a->fix != b->fix) return !a->fix;
    if (a->bp != b->bp) {
        const PlanFile *orig = a->bp ? b : a;
        if (orig->tagged && orig->ok) return !a->bp;
        return a->bp;
    }
    return a->sz > b->sz;
}

/* Патч к базе b: совместимый, новее базы. Если сама база не идёт на этой прошивке — нужен бэкпорт не старее её.
   У базы без пометки прошивки бэкпорт рядом (мелкий, без версии или той же) — тоже ставим: видимо, он и нужен. */
static int pick_patch(const PlanFile *f, int nf, const char *grp, int b)
{
    int best = -1;
    const PlanFile *B = &f[b];
    for (int k = 0; k < nf; k++) {
        const PlanFile *p = &f[k];
        if (k == b || !p->ok || strcmp(p->cusa, grp)) continue;
        /* бэкпорт: так назван, или у патча своя пометка прошивки, а база на этой не идёт («Patch_v1.01_[5.05-9.0]») */
        bool bp_fix = (p->bp || (p->tagged && !B->ok)) && (p->v >= B->v || !p->hasv);
        bool rus_addon = p->rus && !B->rus && !p->hasv && !p->mark && p->sz < B->sz;   /* «02_rus_text.pkg» рядом с игрой */
        if (!B->ok) { if (!bp_fix) continue; }
        else if (p->v <= B->v && !(bp_fix && !B->tagged && p->sz < B->sz / 2) && !rus_addon) continue;
        if (best < 0 || better_patch(p, &f[best])) best = k;
    }
    return best;
}

int inst_plan(const char *const *files, const uint64_t *sizes, int n, int fw100, const char *voice, const char *title,
              int *out, int max_out, char *reason, int reason_sz)
{
    /* База — полная игра: версия ≤ 1.00 или помечена «Game/FULLGAME/Repack»; если таких нет — самый крупный PKG,
       не похожий на обновление. База не под эту прошивку годится, только если к ней есть бэкпорт-патч.
       Патч — самая новая совместимая версия. В одной раздаче бывает несколько игр (разные CUSA) —
       подбираем каждую отдельно, чтобы патч не лёг на чужую игру. */
    int nf = 0, ndlc = 0;
    PlanFile *f = calloc(n ? (size_t)n : 1, sizeof *f);
    int *dlc = malloc(sizeof *dlc * (size_t)(n ? n : 1));
    if (!f || !dlc) { free(f); free(dlc); if (reason) snprintf(reason, (size_t)reason_sz, "Нет памяти"); return 0; }

    for (int i = 0; i < n; i++) {
        const char *nm = files[i];
        const char *dot = strrchr(nm, '.');
        if (!dot || strcasecmp(dot, ".pkg")) continue;
        bool vo = false;
        const char *vm = strstr(nm, VOICE_MARK);
        if (vm) {
            char tag[32];
            inst_voice_copy(vm + strlen(VOICE_MARK), tag, sizeof tag);
            if (!voice || strcmp(tag, voice)) continue;   /* чужая озвучка (или выбрана оригинальная) */
            vo = true;
        }
        if (is_dlc(nm)) { dlc[ndlc++] = i; continue; }
        PlanFile *p = &f[nf++];
        const char *bn = base_name(nm);
        char range[64] = "";
        p->i = i;
        p->tagged = get_range(nm, range, sizeof range);
        p->ok = !p->tagged || fw_range_supports(range, fw100);
        p->v = get_version(nm);
        p->hasv = p->v >= 0;
        if (p->v < 0) p->v = 100;   /* версии в имени нет — считаем игрой 1.00 */
        p->bp = is_backport(nm);
        p->vo = vo;
        p->rus = has_ci(bn, "RUS");
        p->fix = is_info_fix(bn);
        p->mark = is_full(bn);
        /* без версии в имени — игра, если это не бэкпорт и не обновление («02_Backport_[5.05-7.55]» — патч к игре) */
        p->upd = is_update(bn);
        p->full = (p->v <= 100 && (p->hasv || (!p->bp && !p->upd))) || p->mark;
        p->sz = sizes ? sizes[i] : 0;
        cusa_of(nm, p->cusa);
    }

    /* крошечный PKG без версии рядом с игрой в 20+ раз больше — допконтент («Unlock-Offline», «Skin.Pack» на 1 МБ):
       ставим после игры, как DLC, а не вместо неё */
    uint64_t maxsz = 0;
    for (int k = 0; k < nf; k++) if (f[k].sz > maxsz) maxsz = f[k].sz;
    for (int k = 0; k < nf; k++)
        if (f[k].sz && !f[k].hasv && !f[k].mark && !f[k].upd && !f[k].bp && !f[k].vo && f[k].sz * 20 < maxsz) { dlc[ndlc++] = f[k].i; f[k--] = f[--nf]; }

    /* файл без CUSA в имени — к игре соседа по папке («Sigma_PS4-HR/…-HR.pkg» рядом с «…CUSA25889…») */
    for (int k = 0; k < nf; k++) {
        const char *nk = files[f[k].i], *sk = strrchr(nk, '/');
        for (int j = 0; j < nf && !f[k].cusa[0] && sk; j++) {
            const char *nj = files[f[j].i], *sj = strrchr(nj, '/');
            if (f[j].cusa[0] && sj && sj - nj == sk - nk && !strncmp(nj, nk, (size_t)(sk - nk))) memcpy(f[k].cusa, f[j].cusa, 10);
        }
    }
    /* одна CUSA (или ни одной) — всё одна игра; файлы без CUSA тогда тоже к ней */
    int ncusa = 0;
    for (int k = 0; k < nf; k++) {
        bool seen = !f[k].cusa[0];
        for (int j = 0; j < k && !seen; j++) seen = !strcmp(f[j].cusa, f[k].cusa);
        ncusa += !seen;
    }
    if (ncusa <= 1) for (int k = 0; k < nf; k++) f[k].cusa[0] = 0;
    /* в названии раздачи одна CUSA, а в файлах несколько — это регионы (EU/US) одной игры: берём названную */
    char want[10] = "";
    if (ncusa > 1 && title) {
        cusa_of(title, want);
        const char *c = strstr(title, "CUSA");
        if (c && strstr(c + 4, "CUSA")) want[0] = 0;   /* в названии несколько игр */
        bool found = false;
        for (int k = 0; k < nf && want[0]; k++) found |= !strcmp(f[k].cusa, want);
        if (!found) want[0] = 0;
    }

    int count = 0, games = 0;
    bool any_bp = false;
    for (int g = 0; g < nf; g++) {
        const char *grp = f[g].cusa;
        bool first = true;
        for (int j = 0; j < g && first; j++) first = strcmp(f[j].cusa, grp) != 0;
        if (!first || (want[0] && strcmp(grp, want))) continue;   /* группа уже разобрана или не та игра */

        bool has_full = false, has_plain = false;   /* plain — не обновление и не бэкпорт: база, если полных нет */
        uint64_t game_sz = 0;   /* самая крупная полная игра не-бэкпорт (под любую прошивку) */
        for (int k = 0; k < nf; k++) {
            if (strcmp(f[k].cusa, grp)) continue;
            has_full |= f[k].full;
            has_plain |= !f[k].upd && !f[k].bp;
            if (f[k].full && !f[k].bp && f[k].sz > game_sz) game_sz = f[k].sz;
        }
        int base = -1, patch = -1;
        for (int pass = 0; pass < 2 && base < 0; pass++)   /* 0 — база под прошивку, 1 — спасённая бэкпортом */
            for (int k = 0; k < nf; k++) {
                const PlanFile *p = &f[k];
                if (strcmp(p->cusa, grp) || p->ok != (pass == 0)) continue;
                if (has_full ? !p->full : p->upd || (p->bp && has_plain)) continue;
                if (p->bp && p->sz && p->sz * 4 < game_sz) continue;   /* «v1.00_BACKPORT» на 159 МБ — патч к игре [11.50] на 9 ГБ */
                if (pass == 1 && pick_patch(f, nf, grp, k) < 0) continue;
                if (base < 0 || better_base(p, &f[base])) base = k;
            }
        if (base < 0) continue;
        patch = pick_patch(f, nf, grp, base);
        games++;
        any_bp |= f[base].bp || !f[base].ok || (patch >= 0 && f[patch].bp);
        if (count < max_out) out[count++] = f[base].i;
        if (patch >= 0 && count < max_out) out[count++] = f[patch].i;
    }

    if (!count) {   /* игры в раздаче нет — только патч к уже установленной (а если игра есть, но не под эту прошивку — ничего) */
        int best = -1;
        bool game = false;
        for (int k = 0; k < nf; k++) game |= f[k].full;
        for (int k = 0; k < nf && !game; k++)
            if (f[k].ok && f[k].v > 100 && (best < 0 || better_patch(&f[k], &f[best]))) best = k;
        if (best >= 0 && max_out > 0) out[count++] = f[best].i;
        if (reason) snprintf(reason, (size_t)reason_sz, count ? "Только патч — нужна установленная игра"
                                                               : "Нет совместимых PKG для прошивки %d.%02d", fw100 / 100, fw100 % 100);
        free(f);
        free(dlc);
        return count;
    }
    for (int i = 0; i < ndlc && count < max_out; i++) out[count++] = dlc[i];   /* DLC — только вместе с игрой */

    if (reason) {
        if (games > 1) snprintf(reason, (size_t)reason_sz, "В раздаче игр: %d%s", games, any_bp ? ", с бэкпортом" : "");
        else if (any_bp) snprintf(reason, (size_t)reason_sz, "Будет установлен бэкпорт");
        else snprintf(reason, (size_t)reason_sz, "Совместимо");
    }
    free(f);
    free(dlc);
    return count;
}

/* Системная библиотека AppInstUtil: подгружаем на лету (линковать её напрямую нельзя — модуль
   не грузится у homebrew-пакета); из песочницы её не видно (ENOENT), поэтому грузим в окне GoldHEN. */
static void *aiu(const char *sym)
{
    static int h;
    if (h <= 0) {
        const char *mod = "/system/common/lib/libSceAppInstUtil.sprx";
        h = (int)sceKernelLoadStartModule(mod, 0, NULL, 0, NULL, NULL);
        if (h <= 0 && gh_enter()) {
            h = (int)sceKernelLoadStartModule(mod, 0, NULL, 0, NULL, NULL);
            gh_leave();
        }
        if (h <= 0) { log_printf("AppInstUtil: module 0x%x", (unsigned)h); return NULL; }
        int (*init)(void) = NULL;
        sceKernelDlsym(h, "sceAppInstUtilInitialize", (void **)&init);
        log_printf("AppInstUtil: init 0x%x", init ? (unsigned)init() : 0xffffffffu);
    }
    void *f = NULL;
    sceKernelDlsym(h, sym, &f);
    if (!f) log_printf("AppInstUtil: нет %s", sym);
    return f;
}

/* Удаление игры вместе с патчем. */
int inst_uninstall(const char *tid)
{
    int (*unins)(const char *) = aiu("sceAppInstUtilAppUnInstall");
    int (*unins_pat)(const char *) = aiu("sceAppInstUtilAppUnInstallPat");
    if (!unins) return -1;
    if (unins_pat) log_printf("uninstall %s: patch 0x%x", tid, (unsigned)unins_pat(tid));
    int rc = unins(tid);
    log_printf("uninstall %s: 0x%x", tid, (unsigned)rc);
    if (rc != 0 && gh_enter()) {   /* права приложения могут не пускать к удалению — повторяем вне песочницы */
        rc = unins(tid);
        gh_leave();
        log_printf("uninstall %s вне песочницы: 0x%x", tid, (unsigned)rc);
    }
    return rc;
}

const char *inst_strerror(int rc)
{
    static char buf[200];
    switch (rc) {
    case 0:   return NULL;
    case -1:  return "Это не PKG или файл повреждён — удалите загрузку и скачайте заново";
    case -2:
        snprintf(buf, sizeof buf, "Пакету нужна прошивка %d.%02d, а на консоли %s — ищите раздачу под свою прошивку (бэкпорт)",
                 s_need_fw / 100, s_need_fw % 100, fw_str());
        return buf;
    case -3:
        snprintf(buf, sizeof buf, "Это патч или DLC, а игры %s на консоли нет. Поставьте игру; если она уже стоит — у вас другой регион (другой CUSA)", s_tid);
        return buf;
    case -10: return "Включите в GoldHEN: Server Settings → Enable BinLoader Server";
    case -11: return "Установщик PS4 не отвечает — обычно в Уведомления → Загрузки висит прошлая попытка этой игры. Удалите её там и перезапустите консоль";
    case -12: return "Этот пакет уже висит в Уведомления → Загрузки — удалите его там";
    case -18: return "Установка отменена";
    case -14: return "PS4 час не забирает пакет: проверьте Уведомления → Загрузки (не на паузе ли) и место на консоли";
    case -15: return "Порт 8787 занят другой программой (другой магазин или торрент-клиент) — уберите её из автозагрузки GoldHEN и перезапустите консоль";
    case -16: return "Установщик PS4 так и не начал забирать пакет — проверьте Уведомления → Загрузки или перезапустите консоль";
    case -17: return "Не запустился установщик пакетов — перезапустите консоль";
    case -13:
        snprintf(buf, sizeof buf, "Установщик PS4 отказал (0x%08X) — перезапустите консоль; если повторится, пришлите лог", rpi_last_error());
        return buf;
    default:
        snprintf(buf, sizeof buf, "Установка не удалась (%d) — пришлите лог", rc);
        return buf;
    }
}
