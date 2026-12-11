#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <dirent.h>
#include <sys/stat.h>
#include <wchar.h>

#include <orbis/Sysmodule.h>
#include <orbis/ImeDialog.h>
#include <orbis/UserService.h>

#include "screens.h"
#include "ui/ui.h"
#include "sys/job.h"
#include "sys/log.h"
#include "sys/fw.h"
#include "net/http.h"
#include "net/net.h"
#include "catalog/catalog.h"
#include "catalog/genres.h"
#include "sys/wishlist.h"
#include "sys/update.h"
#include "dl.h"
#include "install/install.h"
#include "sys/goldhen.h"
#include "sys/fs.h"
#include "sys/config.h"
#include "sys/vfs.h"
#include "files.h"
#include "sys/usbdisk.h"

static ItemDetail *s_detail;
static Job *s_detail_job;
static CatalogItem s_item;           /* открытая карточка (копия: списки могут смениться) */
static int s_pick = -1;              /* окно выбора озвучки: -1 закрыто, 0 — без неё, i+1 — s_detail->voices[i] */
static int s_view = -1;              /* открытый на весь экран скриншот */
static Download *s_fl;               /* «Загрузки» → □: выбор файлов этой загрузки */
static bool s_fl_on[256];
static int s_fl_sel, s_fl_top;

/* «[PS4] Stardew Valley (CUSA06840) [1.63]» -> имя «Stardew Valley», версия «1.63». */

/* «504.3 MB» -> гигабайты */
static double size_gb(const char *t)
{
    double num = 0;
    char unit[8] = "";
    if (!t || sscanf(t, "%lf %7s", &num, unit) != 2) return 0;
    return (unit[0] == 'G' || unit[0] == 'g') ? num : (unit[0] == 'M' || unit[0] == 'm') ? num / 1024.0 : 0;
}

/* ---- фоновые задачи каталога и поиска ---- */

typedef struct { const char *section; int page; int sort; char query[96]; } PageArg;

/* Причина последней неудачи (пишет фоновая задача до своего конца, читаем после). */
static const char *games_word(int n)   /* 1 игра, 3 игры, 5 игр */
{
    int m = n % 100, d = n % 10;
    return m >= 11 && m <= 14 ? "игр" : d == 1 ? "игра" : d >= 2 && d <= 4 ? "игры" : "игр";
}

static char s_why_job[512], s_why_search[512];

/* Сначала полный индекс PS4 (поиск сайта теряет игры: отдаёт ~50 раздач всех платформ),
   потом то, что нашёл сайт, но чего ещё нет в индексе — самые новые раздачи. */
static Catalog *search_all(const char *q)
{
    Catalog *c = genres_search(q, 60);
    Catalog *site = catalog_search(q);
    if (!c) return site;
    for (int i = 0; site && i < site->count; i++) {
        CatalogItem *s = &site->items[i];
        bool dup = false;
        for (int k = 0; k < c->count && !dup; k++) dup = c->items[k].id == s->id;
        if (dup) continue;
        CatalogItem *grown = realloc(c->items, sizeof *grown * (size_t)(c->count + 1));
        if (!grown) break;
        c->items = grown;
        c->items[c->count++] = *s;
        memset(s, 0, sizeof *s);   /* строки теперь у c */
    }
    if (site) catalog_free(site);
    return c;
}

static void *page_job(void *arg)
{
    PageArg *a = arg;
    Catalog *c = a->query[0] ? search_all(a->query) : catalog_page(a->section, a->page, a->sort);
    if (!c) net_why(CATALOG_BASE, a->query[0] ? s_why_search : s_why_job, sizeof s_why_job);
    free(a);
    return c;
}

static Job *s_search_job;

static int  s_cat_idx   = 0; /* активная категория в каталоге */
static int  s_cat_hover = 0; /* курсор в верхней полосе категорий */
static int  s_cat_focus = 0; /* 0 = сетка, 1 = категории, 2 = пагинация */
static int  s_cat_page  = 1;
static int  s_pg_sel    = 0; /* индекс кнопки в полосе пагинации */
static bool s_pg_jump   = false;
static int  s_pg_jump_val = 1;

static void load_catalog(int cat_idx, int page)
{
    if (g_app.job) return;
    int cnt = cat_count();
    if (cat_idx < 0 || cat_idx >= cnt) cat_idx = 0;
    if (page < 1) page = 1;

    const CatDef *def = cat_get(cat_idx);
    s_pg_jump = false;
    s_cat_focus = 0;

    if (def->is_live) {
        s_cat_idx = cat_idx;
        s_cat_hover = cat_idx;
        s_cat_page = page;
        PageArg *a = calloc(1, sizeof *a);
        a->section = def->section;
        a->page = page;
        a->sort = def->sort_code;
        g_app.job = job_start(page_job, a);
        return;
    }

    Catalog *c = genres_page(def->mask, page, 15);
    if (!c) { app_error("Не удалось загрузить категорию"); return; }
    s_cat_idx = cat_idx;
    s_cat_hover = cat_idx;
    s_cat_page = c->page;
    if (g_app.cat) catalog_free(g_app.cat);
    g_app.cat = c;
    g_app.sel = 0;
    g_app.scroll = 0;
}

void screens_start_catalog(int page)
{
    load_catalog(s_cat_idx, page);
}

void screens_search(const char *q);
static void start_search(const char *q)
{
    if (s_search_job || !q[0]) return;
    snprintf(g_app.search_q, sizeof g_app.search_q, "%s", q);
    PageArg *a = calloc(1, sizeof *a);
    snprintf(a->query, sizeof a->query, "%s", q);
    s_search_job = job_start(page_job, a);
    g_app.sel = 0;
    g_app.scroll = 0;
}

/* поиск с пульта отладки (/search?q=) */
void screens_search(const char *q) { g_app.screen = SCREEN_SEARCH; start_search(q); }

typedef struct { CatalogItem item; char url[1200]; } DetailArg;

static void *detail_job(void *arg)
{
    DetailArg *a = arg;
    ItemDetail *d = catalog_detail(&a->item, a->url);
    /* озвучки видны только по именам файлов: смотрим сам торрент (имена в нём лежат открытым текстом) */
    char *body = NULL;
    size_t len = 0;
    if (d && d->torrent[0] && http_get_mem(d->torrent, &body, &len, 4u << 20) == 200 && body) {
        static const char M[] = "RUS_V_";
        for (size_t i = 0; i + sizeof M + 32 < len && d->voice_n < 4; i++) {
            if (memcmp(body + i, M, sizeof M - 1)) continue;
            char tag[32];
            inst_voice_copy(body + i + sizeof M - 1, tag, sizeof tag);
            bool dup = !tag[0];
            for (int k = 0; k < d->voice_n && !dup; k++) dup = !strcmp(d->voices[k], tag);
            if (!dup) snprintf(d->voices[d->voice_n++], sizeof d->voices[0], "%s", tag);
        }
    }
    free(body);
    if (!d) net_why(a->url, s_why_job, sizeof s_why_job);
    free(a->item.title); free(a->item.slug); free(a->item.cover_url);
    free(a);
    return d;
}

static void open_item(const CatalogItem *it, Screen from)
{
    if (s_detail_job) return;
    if (s_detail) { item_detail_free(s_detail); s_detail = NULL; }
    s_pick = -1; s_view = -1;
    free(s_item.title); free(s_item.slug); free(s_item.cover_url);
    s_item = *it;
    s_item.title = strdup(it->title ? it->title : "");
    s_item.slug = strdup(it->slug ? it->slug : "");
    s_item.cover_url = it->cover_url ? strdup(it->cover_url) : NULL;

    DetailArg *a = calloc(1, sizeof *a);
    a->item = s_item;
    a->item.title = strdup(s_item.title);
    a->item.slug = strdup(s_item.slug);
    a->item.cover_url = s_item.cover_url ? strdup(s_item.cover_url) : NULL;
    snprintf(a->url, sizeof a->url, CATALOG_BASE "%s", s_item.slug);
    g_app.item_from = from;
    g_app.screen = SCREEN_ITEM;
    s_detail_job = job_start(detail_job, a);
}

/* для совместимости с main.c */
void screens_start_detail(void)
{
    if (g_app.cat && g_app.sel < g_app.cat->count) open_item(&g_app.cat->items[g_app.sel], SCREEN_CATALOG);
}

/* ---- установленное: /user/app/<TITLE_ID>, названия из appmeta (нужен выход из песочницы) ---- */

typedef struct { char tid[16]; char title[128]; unsigned long long size; } LibItem;
typedef struct { LibItem *items; int count; bool denied; } Library;

static Library *s_lib;
static Job *s_lib_job;

static int lib_cmp(const void *a, const void *b)
{
    return strcasecmp(((const LibItem *)a)->title, ((const LibItem *)b)->title);
}

static void *lib_job(void *arg)
{
    Library *L = calloc(1, sizeof *L);
    if (!gh_enter()) { L->denied = true; return L; }
    DIR *d = opendir("/user/app");
    int cap = 0;
    struct dirent *e;
    while (d && (e = readdir(d))) {
        if (strlen(e->d_name) != 9) continue;   /* CUSA12345, BREW00201 … */
        char p[256];
        snprintf(p, sizeof p, "/user/app/%s/app.pkg", e->d_name);
        long long psz = fs_size(p);
        if (psz < 0) continue;
        if (L->count == cap) { cap = cap ? cap * 2 : 32; L->items = realloc(L->items, (size_t)cap * sizeof *L->items); }
        LibItem *it = &L->items[L->count++];
        memset(it, 0, sizeof *it);
        snprintf(it->tid, sizeof it->tid, "%s", e->d_name);
        it->size = (unsigned long long)psz;
        snprintf(p, sizeof p, "/system_data/priv/appmeta/%s/param.sfo", e->d_name);
        size_t n = 0;
        char *sfo = fs_read_file(p, &n);
        if (!sfo || !sfo_str((const unsigned char *)sfo, n, "TITLE", it->title, sizeof it->title))
            snprintf(it->title, sizeof it->title, "%s", it->tid);
        free(sfo);
        /* иконка игры: копируем из appmeta в кеш, дальше она грузится как обычная картинка app:TID */
        char ic[96];
        snprintf(ic, sizeof ic, HUB_CACHE "/app_%s", it->tid);
        snprintf(p, sizeof p, "/user/appmeta/%s/icon0.png", it->tid);
        if (fs_size(ic) != fs_size(p)) {   /* иконка могла смениться при обновлении игры */
            char *png = fs_read_file(p, &n);
            if (png) { fs_write_file(ic, png, n); free(png); }
        }
    }
    if (d) closedir(d);
    gh_leave();
    if (L->count) qsort(L->items, (size_t)L->count, sizeof *L->items, lib_cmp);
    log_printf("library: %d apps", L->count);
    return L;
}

/* удаление игры: □ — «удалить?», второе □ за 6 с — удаляем */
static char s_del_tid[16];
static uint32_t s_del_until;
static Job *s_del_job;
static int s_del_rc;

static void *del_job(void *arg)
{
    s_del_rc = inst_uninstall(arg);
    return NULL;
}

static void lib_delete_press(void)
{
    if (!s_lib || g_app.sel >= s_lib->count || s_del_job) return;
    LibItem *it = &s_lib->items[g_app.sel];
    if (!strcmp(it->tid, "BREW00201")) { app_error("Себя удалить нельзя — удалите с главного экрана"); return; }
    if (strcmp(s_del_tid, it->tid) || SDL_GetTicks() > s_del_until) {
        snprintf(s_del_tid, sizeof s_del_tid, "%s", it->tid);
        s_del_until = SDL_GetTicks() + 6000;
        app_status("Нажмите □ ещё раз, чтобы удалить «%s»", it->title);
        return;
    }
    s_del_until = 0;
    s_del_job = job_start(del_job, s_del_tid);
    if (!s_del_job) app_error("Не удалось начать удаление");
}

void screens_start_library(void)
{
    if (s_lib_job) return;
    s_lib_job = job_start(lib_job, NULL);
}

int screens_library_count(void) { return s_lib ? s_lib->count : 0; }


static bool is_installed(const char *cusa)
{
    if (!s_lib || !cusa || !cusa[0]) return false;
    for (int i = 0; i < s_lib->count; i++) if (!strncmp(s_lib->items[i].tid, cusa, 9)) return true;
    return false;
}

/* загрузка, относящаяся к игре: процент или -1 */
static Download *download_for(const char *title)
{
    for (int i = 0; i < dl_count(); i++) if (!strcmp(dl_title(dl_get(i)), title)) return dl_get(i);
    return NULL;
}

/* ---- обложки: качаются в фоне, свежие запросы первыми ---- */

#define MAX_REQ 128
static char *s_requested[MAX_REQ];
static int s_req_n;
static char *s_failed[256];
static int s_failed_n;
static SDL_mutex *s_cov_lock;

static int cover_worker(void *ud)
{
    for (;;) {
        char *url = NULL;
        SDL_LockMutex(s_cov_lock);
        if (s_req_n) url = s_requested[--s_req_n];   /* LIFO: то, что сейчас на экране */
        SDL_UnlockMutex(s_cov_lock);
        if (!url) { SDL_Delay(60); continue; }
        char path[600];
        ui_cache_path(url, path, sizeof path);
        char *body = NULL;
        size_t len = 0;
        if (fs_size(path) <= 0) {
            if (http_get_mem(url, &body, &len, 6u * 1024 * 1024) == 200 && body) fs_write_file(path, body, len);
            else {
                SDL_LockMutex(s_cov_lock);
                if (s_failed_n < 256) s_failed[s_failed_n++] = strdup(url);
                SDL_UnlockMutex(s_cov_lock);
            }
        }
        free(body);
        free(url);
    }
    return 0;
}

void screens_cover_request(const char *url)
{
    if (!url || !*url) return;
    if (!s_cov_lock) {
        s_cov_lock = SDL_CreateMutex();
        SDL_Thread *t = thread_big(cover_worker, "covers", NULL);
        if (t) SDL_DetachThread(t);
    }
    SDL_LockMutex(s_cov_lock);
    bool skip = false;
    for (int i = 0; i < s_req_n && !skip; i++) skip = !strcmp(s_requested[i], url);
    for (int i = 0; i < s_failed_n && !skip; i++) skip = !strcmp(s_failed[i], url);
    if (!skip) {
        if (s_req_n >= MAX_REQ) { free(s_requested[0]); memmove(s_requested, s_requested + 1, sizeof(char *) * (MAX_REQ - 1)); s_req_n--; }
        s_requested[s_req_n++] = strdup(url);
    }
    SDL_UnlockMutex(s_cov_lock);
}

/* обложка со скруглением; пока не скачана — аккуратная заглушка */
static void cover(SDL_Rect r, const char *url, int rad)
{
    if (url && ui_cover(url, r, rad, COLOR_BG)) return;
    ui_round(r, rad, COLOR_PANEL2);
    if (url && strncmp(url, "app:", 4)) screens_cover_request(url);
}

/* ---- системная клавиатура PS4 для поиска ---- */

static uint16_t s_ime_buf[80];
enum { IME_SEARCH, IME_PK, IME_HOST, IME_PATH, IME_USER, IME_PASS, IME_MKDIR, IME_RENAME };
static char s_ime_init[128];   /* начальный текст для IME_RENAME */
static int s_ime_for;   /* для чего открыта клавиатура */
static int s_page;   /* настройки: 0 — главная, 1 — торрент-клиент, 2 — сетевые хранилища, 3 — одно хранилище */
static int s_net_i;  /* какое хранилище правим на странице 3 */
static Job *s_net_job;
static int s_net_state;   /* проверка сетевой папки: 0 — не было, 1 — идёт, 2 — ок, 3 — ошибка */
static char s_net_msg[128];
static Job *s_scan_job;                 /* «Найти в сети» */
static char s_scan_ip[16][16];
static int s_scan_n, s_scan_sel = -1;   /* окно найденных серверов; -1 — закрыто */

/* UTF-8 -> UTF-16 (BMP), out всегда с нулём в конце */
static void utf16_from(uint16_t *out, int n, const char *s)
{
    int o = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p && o + 1 < n; ) {
        if (*p < 0x80) out[o++] = *p++;
        else if ((*p & 0xE0) == 0xC0 && p[1]) { out[o++] = (uint16_t)(((p[0] & 0x1F) << 6) | (p[1] & 0x3F)); p += 2; }
        else if ((*p & 0xF0) == 0xE0 && p[1] && p[2]) { out[o++] = (uint16_t)(((p[0] & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F)); p += 3; }
        else p++;
    }
    out[o] = 0;
}

static void ime_open(int target)
{
    s_ime_for = target;
    static bool loaded;
    if (!loaded) { sceSysmoduleLoadModule(ORBIS_SYSMODULE_IME_DIALOG); loaded = true; }
    int32_t uid = -1;
    sceUserServiceInitialize(NULL);
    if (sceUserServiceGetForegroundUser(&uid) != 0) sceUserServiceGetInitialUser(&uid);
    static const char *titles[] = { "Поиск игры", "Passkey rutracker", "Адрес сервера (IP)", "Путь", "Пользователь", "Пароль",
                                    "Новая папка", "Новое имя" };
    static uint16_t title[40];
    utf16_from(title, 40, titles[target]);
    NetStore *ns = &g_cfg.net[s_net_i];
    const char *cur = target == IME_HOST ? ns->host : target == IME_PATH ? ns->path : target == IME_USER ? ns->user
                    : target == IME_RENAME ? s_ime_init : "";
    utf16_from(s_ime_buf, 80, cur);   /* правим текущее значение, а не набираем заново */
    OrbisImeDialogSetting p;
    memset(&p, 0, sizeof p);
    p.userId = (uint32_t)uid;
    p.type = target == IME_SEARCH || target >= IME_MKDIR ? ORBIS_TYPE_DEFAULT : ORBIS_TYPE_BASIC_LATIN;
    p.supportedLanguages = 0;
    p.enterLabel = ORBIS_BUTTON_LABEL_DEFAULT;
    p.maxTextLength = 60;
    p.inputTextBuffer = (wchar_t *)s_ime_buf;   /* PS4 ждёт UTF-16, wchar_t тулчейна 4 байта — отдаём свой буфер */
    p.title = (const wchar_t *)title;
    p.posx = 960; p.posy = 540;
    p.horizontalAlignment = ORBIS_H_CENTER;
    p.verticalAlignment = ORBIS_V_CENTER;
    int rc = sceImeDialogInit(&p, NULL);
    log_printf("ime init rc=0x%x", (unsigned)rc);
    g_app.ime_open = rc == 0;
    if (rc != 0) app_error("Клавиатура не открылась (0x%08x)", (unsigned)rc);
}

static void ime_poll(void)
{
    if (!g_app.ime_open) return;
    if (sceImeDialogGetStatus() != ORBIS_DIALOG_STATUS_STOPPED) return;
    OrbisDialogResult res;
    memset(&res, 0, sizeof res);
    sceImeDialogGetResult(&res);
    sceImeDialogTerm();
    g_app.ime_open = false;
    log_printf("ime closed status=%d", (int)res.endstatus);
    if (res.endstatus != ORBIS_DIALOG_OK) return;
    char q[192];
    size_t o = 0;
    for (int i = 0; s_ime_buf[i] && o + 4 < sizeof q; i++) {   /* UTF-16 -> UTF-8 */
        uint16_t c = s_ime_buf[i];
        if (c < 0x80) q[o++] = (char)c;
        else if (c < 0x800) { q[o++] = (char)(0xC0 | (c >> 6)); q[o++] = (char)(0x80 | (c & 0x3F)); }
        else { q[o++] = (char)(0xE0 | (c >> 12)); q[o++] = (char)(0x80 | ((c >> 6) & 0x3F)); q[o++] = (char)(0x80 | (c & 0x3F)); }
    }
    q[o] = 0;
    if (s_ime_for >= IME_MKDIR) { files_ime_done(s_ime_for == IME_MKDIR, q); return; }
    if (s_ime_for >= IME_HOST) {   /* поля сетевой папки; пароль в журнал не пишем */
        NetStore *ns = &g_cfg.net[s_net_i];
        char *dst = s_ime_for == IME_HOST ? ns->host : s_ime_for == IME_PATH ? ns->path : s_ime_for == IME_USER ? ns->user : ns->pass;
        size_t cap = s_ime_for == IME_PATH ? sizeof ns->path : sizeof ns->host;
        if (strlen(q) >= cap) { app_error("Слишком длинно"); return; }
        snprintf(dst, cap, "%s", q);
        cfg_save();
        vfs_net_reset(s_net_i);
        s_net_state = 0;
        return;
    }
    if (s_ime_for == IME_PK) {   /* ключ — секрет: в журнал не пишем */
        if (!cfg_set_rt_pk(q)) { app_error("Ключ — только латинские буквы и цифры"); return; }
        cfg_save();
        app_status(g_cfg.rt_pk[0] ? "Ключ rutracker сохранён" : "Ключ rutracker удалён");
        return;
    }
    log_printf("search query '%s'", q);
    if (q[0]) start_search(q);   /* пустой ввод — как отмена */
}

void screens_ime_files(bool mkdir, const char *init)
{
    snprintf(s_ime_init, sizeof s_ime_init, "%s", init);
    ime_open(mkdir ? IME_MKDIR : IME_RENAME);
}

void screens_poll_jobs(void)
{
    ime_poll();
    if (s_lib_job && !job_running(s_lib_job)) {
        Library *L = job_result(s_lib_job);
        job_destroy(s_lib_job);
        s_lib_job = NULL;
        if (!L) { L = calloc(1, sizeof *L); L->denied = true; }
        if (s_lib) { free(s_lib->items); free(s_lib); }
        s_lib = L;
    }
    if (s_del_job && !job_running(s_del_job)) {
        job_destroy(s_del_job);
        s_del_job = NULL;
        if (s_del_rc == 0) app_status("Удалено");
        else app_error("PS4 не дала удалить (0x%08x) — удалите с главного экрана", (unsigned)s_del_rc);
        s_del_tid[0] = 0;
        screens_start_library();
    }
    if (s_search_job && !job_running(s_search_job)) {
        Catalog *c = job_result(s_search_job);
        job_destroy(s_search_job);
        s_search_job = NULL;
        if (!c) app_error("Поиск не удался: %s", s_why_search);
        if (g_app.search) catalog_free(g_app.search);
        g_app.search = c;
    }
    if (s_detail_job && !job_running(s_detail_job)) {
        ItemDetail *d = job_result(s_detail_job);
        job_destroy(s_detail_job);
        s_detail_job = NULL;
        if (g_app.screen != SCREEN_ITEM) {
            item_detail_free(d);
        } else if (!d) {
            app_error("Страница игры не открылась: %s", s_why_job);
            g_app.screen = g_app.item_from;
        } else {
            if (s_detail) item_detail_free(s_detail);
            s_detail = d;
            for (int i = 0; i < d->shot_n; i++) screens_cover_request(d->shots[i]);
        }
    }
    if (!g_app.job || job_running(g_app.job)) return;

    void *res = job_result(g_app.job);
    job_destroy(g_app.job);
    g_app.job = NULL;

    Catalog *c = res;
    if (!c) { app_error("Каталог не загрузился: %s", s_why_job); return; }
    if (g_app.cat) catalog_free(g_app.cat);
    g_app.cat = c;
    s_cat_page = c->page;
    g_app.sel = 0;
    g_app.scroll = 0;
}

/* ---- сетка плиток ---- */

#define COLS   5
#define GAP    24
#define CAP_H  92    /* подпись под обложкой: название + строка размера */

typedef struct { int x0, w, cw, ch, top, rows_vis; } Grid;

static Grid grid_geom_ex(int top_extra, int bottom_extra, float ratio)   /* ratio = высота / ширина обложки */
{
    Grid g;
    g.x0 = SIDEBAR_W + 40;
    g.w = g_app.W - g.x0 - 40;
    g.cw = (g.w - GAP * (COLS - 1)) / COLS;
    g.ch = (int)(g.cw * ratio);
    g.top = HEADER_H + 8 + top_extra;
    g.rows_vis = (g_app.H - g.top - FOOTER_H - bottom_extra + GAP) / (g.ch + CAP_H + GAP);
    if (g.rows_vis < 1) g.rows_vis = 1;
    return g;
}

static Grid grid_geom(float ratio)
{
    return grid_geom_ex(0, 0, ratio);
}

/* g_app.scroll — первая видимая строка */
static void grid_scroll(const Grid *g, int count)
{
    if (g_app.sel >= count) g_app.sel = count ? count - 1 : 0;
    int row = g_app.sel / COLS;
    if (row < g_app.scroll) g_app.scroll = row;
    if (row >= g_app.scroll + g->rows_vis) g_app.scroll = row - g->rows_vis + 1;
}

static void tile_ex(const Grid *g, int i, const char *cover_url, const char *title, const char *meta,
                    const char *badge, uint32_t badge_col, bool sel, bool liked)
{
    int col = i % COLS, row = i / COLS - g_app.scroll;
    if (row < 0 || row >= g->rows_vis) return;
    SDL_Rect c = { g->x0 + col * (g->cw + GAP), g->top + row * (g->ch + CAP_H + GAP), g->cw, g->ch };
    if (sel) ui_round((SDL_Rect){ c.x - 5, c.y - 5, c.w + 10, c.h + 10 }, 18, COLOR_ACCENT);
    if (sel) ui_round((SDL_Rect){ c.x - 2, c.y - 2, c.w + 4, c.h + 4 }, 15, COLOR_BG);
    cover(c, cover_url, 14);
    if (badge) ui_chip(c.x + 10, c.y + 10, badge, badge_col, 0x0e1014);
    if (liked) {
        SDL_Rect hr = { c.x + c.w - 42, c.y + 8, 34, 34 };
        ui_round(hr, 17, 0x0e1014);
        int hw = font_width(g_font_small, "♥");
        ui_text_f(g_font_small, hr.x + (hr.w - hw) / 2, hr.y + 5, COLOR_LIKE, "♥");
    }
    ui_clip_text(c.x + 2, c.y + c.h + 12, c.w - 4, sel ? COLOR_TEXT : 0xc9ced8, title);
    if (meta) ui_text_f(g_font_small, c.x + 2, c.y + c.h + 52, COLOR_DIM, meta);
}

static void tile(const Grid *g, int i, const char *cover_url, const char *title, const char *meta,
                 const char *badge, uint32_t badge_col)
{
    tile_ex(g, i, cover_url, title, meta, badge, badge_col, i == g_app.sel, false);
}

/* стрелки по сетке; true — клавиша обработана */
static bool grid_nav(int key, int count)
{
    if (!count) return false;
    if (key == SDLK_LEFT && g_app.sel % COLS) { g_app.sel--; return true; }
    if (key == SDLK_RIGHT && g_app.sel % COLS < COLS - 1 && g_app.sel + 1 < count) { g_app.sel++; return true; }
    if (key == SDLK_UP && g_app.sel >= COLS) { g_app.sel -= COLS; return true; }
    if (key == SDLK_DOWN && g_app.sel + COLS < count) { g_app.sel += COLS; return true; }
    if (key == SDLK_DOWN && g_app.sel / COLS < (count - 1) / COLS) { g_app.sel = count - 1; return true; }
    return false;
}

typedef const CatalogItem *(*ItemAtFn)(const void *ctx, int idx);

static const CatalogItem *catalog_item_at(const void *ctx, int idx)
{
    return &((const Catalog *)ctx)->items[idx];
}

static const CatalogItem *wishlist_item_at(const void *ctx, int idx)
{
    (void)ctx;
    return wishlist_get(idx);
}

static void draw_items_grid(ItemAtFn get_item, const void *ctx, int count,
                            int top_extra, int bottom_extra, float ratio, bool focused)
{
    Grid g = grid_geom_ex(top_extra, bottom_extra, ratio);
    grid_scroll(&g, count);
    for (int i = 0; i < count; i++) {
        const CatalogItem *it = get_item(ctx, i);
        if (!it) continue;
        char name[256], ver[32], meta[96];
        dl_clean_title(it->title, name, sizeof name, ver, sizeof ver);
        snprintf(meta, sizeof meta, "%s%s%s%s", it->size_text, ver[0] ? "  ·  " : "",
                 ver[0] >= '0' && ver[0] <= '9' ? "v" : "", ver);
        const char *badge = NULL;
        uint32_t bc = COLOR_OK;
        char pct[24];
        Download *d = download_for(it->title);
        if (d && dl_state(d) != DL_DONE && dl_state(d) != DL_ERROR) {
            snprintf(pct, sizeof pct, "%d%%", (int)(dl_progress(d) * 100));
            badge = pct; bc = COLOR_ACCENT;
        } else if (is_installed(it->cusa)) badge = "Установлено";
        tile_ex(&g, i, it->cover_url, name, meta, badge, bc, focused && i == g_app.sel, wishlist_has(it));
    }
}

static void draw_list_grid(Catalog *c)
{
    draw_items_grid(catalog_item_at, c, c->count, 0, 0, 1.12f, true);
}

static void empty_state(const char *title, const char *hint)
{
    ui_text_f(g_font_big, SIDEBAR_W + 40 + (g_app.W - SIDEBAR_W - 80) / 2 - font_width(g_font_big, title) / 2,
              g_app.H / 2 - 50, COLOR_TEXT, title);
    if (hint) ui_text_center(SIDEBAR_W + (g_app.W - SIDEBAR_W) / 2, g_app.H / 2 + 10, COLOR_DIM, hint);
}

static void draw_cat_bar(void)
{
    int cnt = cat_count();
    int w[24];
    for (int i = 0; i < cnt && i < 24; i++) w[i] = font_width(g_font_small, cat_get(i)->name) + 28;

    int bar_x = SIDEBAR_W + 40;
    int bar_w = g_app.W - bar_x - 40;
    int bar_y = HEADER_H + 2;
    int inner_x = bar_x + 24;
    int inner_w = bar_w - 48;
    int gap = 10;

    int active = s_cat_focus == 1 ? s_cat_hover : s_cat_idx;
    if (active < 0) active = 0;
    if (active >= cnt) active = cnt - 1;

    int first = 0;
    while (first < active) {
        int sum = 0;
        for (int i = first; i <= active; i++) sum += w[i] + (i > first ? gap : 0);
        if (sum <= inner_w) break;
        first++;
    }
    while (first > 0) {
        int sum = 0;
        for (int i = first - 1; i < cnt; i++) sum += w[i] + (i > first - 1 ? gap : 0);
        if (sum > inner_w) break;
        first--;
    }

    if (first > 0) ui_text_f(g_font_small, bar_x + 2, bar_y + 8, COLOR_DIM, "‹");

    int cx = inner_x;
    int last = first - 1;
    for (int i = first; i < cnt; i++) {
        if (cx + w[i] > inner_x + inner_w) break;
        bool is_cur = i == s_cat_idx;
        bool is_hov = s_cat_focus == 1 && i == s_cat_hover;
        uint32_t bg = is_cur ? COLOR_ACCENT : COLOR_PANEL2;
        uint32_t bd = is_hov ? (is_cur ? 0xffffff : COLOR_ACCENT) : bg;
        uint32_t fg = (is_cur || is_hov) ? 0xffffff : COLOR_DIM;
        ui_round_outline((SDL_Rect){ cx, bar_y, w[i], 40 }, 20, 2, bd, bg);
        ui_text_f(g_font_small, cx + 14, bar_y + 8, fg, cat_get(i)->name);
        cx += w[i] + gap;
        last = i;
    }
    if (last < cnt - 1) ui_text_f(g_font_small, bar_x + bar_w - 16, bar_y + 8, COLOR_DIM, "›");
}

typedef enum { PG_PREV, PG_NUM, PG_DOTS, PG_NEXT, PG_JUMP } PgType;

typedef struct {
    PgType type;
    int    page;
    char   label[24];
    bool   enabled;
} PgBtn;

static int build_pg_buttons(int cur, int total, PgBtn out[], int max_out)
{
    if (total < 1) total = 1;
    if (cur < 1) cur = 1;
    if (cur > total) cur = total;
    int n = 0;

    if (n < max_out) {
        out[n++] = (PgBtn){ PG_PREV, cur - 1, "‹ L2", cur > 1 };
    }
    if (n < max_out) {
        out[n++] = (PgBtn){ PG_NUM, 1, "1", true };
    }
    if (total > 1) {
        int w0 = cur - 2; if (w0 < 2) w0 = 2;
        int w1 = cur + 2; if (w1 > total - 1) w1 = total - 1;
        if (w0 > 2 && n < max_out) out[n++] = (PgBtn){ PG_DOTS, 0, "…", false };
        for (int p = w0; p <= w1 && n < max_out; p++) {
            PgBtn b = { PG_NUM, p, "", true };
            snprintf(b.label, sizeof b.label, "%d", p);
            out[n++] = b;
        }
        if (w1 < total - 1 && n < max_out) out[n++] = (PgBtn){ PG_DOTS, 0, "…", false };
        if (n < max_out) {
            PgBtn b = { PG_NUM, total, "", true };
            snprintf(b.label, sizeof b.label, "%d", total);
            out[n++] = b;
        }
    }
    if (n < max_out) {
        out[n++] = (PgBtn){ PG_NEXT, cur + 1, "R2 ›", cur < total };
    }
    if (total > 1 && n < max_out) {
        out[n++] = (PgBtn){ PG_JUMP, cur, "Стр. №", true };
    }
    return n;
}

static int pg_find_cur_idx(const PgBtn btns[], int cnt, int cur)
{
    for (int i = 0; i < cnt; i++) {
        if (btns[i].type == PG_NUM && btns[i].page == cur) return i;
    }
    return 0;
}

static int pg_step(const PgBtn btns[], int cnt, int sel, int dir)
{
    int p = sel + dir;
    while (p >= 0 && p < cnt && btns[p].type == PG_DOTS) p += dir;
    if (p < 0 || p >= cnt) return sel;
    return p;
}

static void draw_pg_bar(int cur, int total)
{
    PgBtn btns[16];
    int cnt = build_pg_buttons(cur, total, btns, 16);
    int w[16], total_w = 0, gap = 10;
    for (int i = 0; i < cnt; i++) {
        if (btns[i].type == PG_DOTS) w[i] = font_width(g_font_small, btns[i].label) + 8;
        else {
            w[i] = font_width(g_font_small, btns[i].label) + 28;
            if (w[i] < 44) w[i] = 44;
        }
        total_w += w[i] + (i > 0 ? gap : 0);
    }

    int x = SIDEBAR_W + (g_app.W - SIDEBAR_W - total_w) / 2;
    int y = g_app.H - FOOTER_H - 50;
    for (int i = 0; i < cnt; i++) {
        if (btns[i].type == PG_DOTS) {
            ui_text_f(g_font_small, x + 4, y + 8, COLOR_DIM, btns[i].label);
        } else {
            bool is_cur = btns[i].type == PG_NUM && btns[i].page == cur;
            bool is_hov = s_cat_focus == 2 && i == s_pg_sel;
            uint32_t bg = is_cur ? COLOR_ACCENT : (btns[i].enabled ? COLOR_PANEL2 : COLOR_PANEL);
            uint32_t bd = is_hov ? (is_cur ? 0xffffff : COLOR_ACCENT) : bg;
            uint32_t fg = is_cur ? 0xffffff : (btns[i].enabled ? COLOR_TEXT : 0x555b66);
            ui_round_outline((SDL_Rect){ x, y, w[i], 40 }, 20, 2, bd, bg);
            int tw = font_width(g_font_small, btns[i].label);
            ui_text_f(g_font_small, x + (w[i] - tw) / 2, y + 8, fg, btns[i].label);
        }
        x += w[i] + gap;
    }
}

static void draw_pg_jump(int total)
{
    int mw = 480, mh = 230;
    int mx = SIDEBAR_W + (g_app.W - SIDEBAR_W - mw) / 2;
    int my = (g_app.H - mh) / 2;
    ui_round_outline((SDL_Rect){ mx, my, mw, mh }, 20, 3, COLOR_ACCENT, COLOR_PANEL);
    ui_text_center(mx + mw / 2, my + 24, COLOR_TEXT, "Перейти на страницу");
    char num[48];
    snprintf(num, sizeof num, "%d  /  %d", s_pg_jump_val, total > 0 ? total : 1);
    ui_text_f(g_font_big, mx + (mw - font_width(g_font_big, num)) / 2, my + 78, COLOR_ACCENT, num);
    ui_text_center(mx + mw / 2, my + 144, COLOR_DIM, "← →  ±1      ↑ ↓ / L2 R2  ±10");
    ui_text_center(mx + mw / 2, my + 182, COLOR_TEXT, "✕ перейти      ○ отмена");
}

void screens_draw_catalog(void)
{
    const CatDef *def = cat_get(s_cat_idx);
    char sub[128] = "";
    if (g_app.cat) {
        if (!def->is_live)
            snprintf(sub, sizeof sub, "%s · стр. %d / %d (%d %s)",
                     def->name, g_app.cat->page, g_app.cat->total_pages, g_app.cat->total_items, games_word(g_app.cat->total_items));
        else
            snprintf(sub, sizeof sub, "%s · стр. %d / %d",
                     def->name, g_app.cat->page, g_app.cat->total_pages);
    } else {
        snprintf(sub, sizeof sub, "%s", def->name);
    }
    ui_header("Каталог", sub);
    draw_cat_bar();

    if (!g_app.cat) {
        if (g_app.job) ui_spinner(SIDEBAR_W + (g_app.W - SIDEBAR_W) / 2, g_app.H / 2, COLOR_ACCENT);
        else if (!s_why_job[0]) empty_state("Каталог не загрузился", "△ — попробовать ещё раз");
        else {   /* причина остаётся на экране, а не только во всплывашке */
            int cx = SIDEBAR_W + (g_app.W - SIDEBAR_W) / 2;
            empty_state("Каталог не загрузился", NULL);
            ui_text_wrapped(g_font, cx - 560, g_app.H / 2 + 10, 1120, 3, COLOR_DIM, s_why_job);
            ui_text_center(cx, g_app.H / 2 + 140, COLOR_DIM, "△ — попробовать ещё раз");
        }
        ui_footer(s_cat_focus == 1 ? "✕ выбрать     ← → категория     ↓ к играм     ○ отмена"
                                   : "△ обновить     ↑ категории     L1 / R1 разделы");
        return;
    }
    if (g_app.job) ui_spinner(g_app.W - 70, 46, COLOR_ACCENT);
    if (!g_app.cat->count) {
        empty_state("В этой категории пока пусто", "Выберите другую категорию выше (↑)");
        draw_pg_bar(g_app.cat->page, g_app.cat->total_pages);
        ui_footer(s_cat_focus == 1 ? "✕ выбрать     ← → категория     ↓ назад     L1 / R1 разделы"
                                   : "↑ категории     □ поиск     L1 / R1 разделы");
        return;
    }

    draw_items_grid(catalog_item_at, g_app.cat, g_app.cat->count, 54, 56, 0.94f, s_cat_focus == 0);
    draw_pg_bar(g_app.cat->page, g_app.cat->total_pages);
    if (s_pg_jump) draw_pg_jump(g_app.cat->total_pages);

    if (s_cat_focus == 1)
        ui_footer("✕ выбрать     ← → категория     ↓ к играм     □ поиск");
    else if (s_cat_focus == 2)
        ui_footer("✕ перейти     ← → страница     ↑ к играм     L2 / R2 пред./след.");
    else
        ui_footer("✕ открыть     △ хочу поиграть     □ поиск     L2 / R2 страницы     ↑ категории");
}

void screens_draw_wishlist(void)
{
    int n = wishlist_count();
    if (n > 0 && g_app.sel >= n) g_app.sel = n - 1;
    if (n == 0) g_app.sel = 0;

    char sub[64] = "";
    if (n > 0) snprintf(sub, sizeof sub, "%d %s", n, games_word(n));
    ui_header("Хочу поиграть", n > 0 ? sub : "Личный список игр");
    if (!n) {
        empty_state("Список «Хочу поиграть» пуст", "Нажмите △ на любой игре в каталоге, поиске или карточке");
        ui_footer("□ поиск     L1 / R1 разделы");
        return;
    }
    draw_items_grid(wishlist_item_at, NULL, n, 0, 0, 1.12f, true);
    ui_footer("✕ открыть     △ убрать из списка     □ поиск     L1 / R1 разделы");
}

void screens_draw_search(void)
{
    char sub[128];
    if (g_app.search_q[0]) snprintf(sub, sizeof sub, "«%s» · %d", g_app.search_q, g_app.search ? g_app.search->count : 0);
    ui_header("Поиск", g_app.search_q[0] ? sub : "Игры для PS4 на love-games1");
    if (s_search_job) { ui_spinner(SIDEBAR_W + (g_app.W - SIDEBAR_W) / 2, g_app.H / 2, COLOR_ACCENT); ui_footer(""); return; }
    if (!g_app.search || !g_app.search->count) {
        empty_state(g_app.search ? "Ничего не нашлось" : "Что ищем?",
                    "✕ ввести название     △ классика PS1 / PS2, уже собранная для PS4");
        ui_text_center(SIDEBAR_W + (g_app.W - SIDEBAR_W) / 2, g_app.H / 2 + 60, COLOR_DIM,
                       "На клавиатуре буква или символ выбирается кнопкой ○");
        ui_footer("✕ клавиатура     △ классика PS1/PS2     L1 / R1 разделы");
        return;
    }
    draw_list_grid(g_app.search);
    ui_footer("✕ открыть     △ хочу поиграть     □ новый поиск     L1 / R1 разделы");
}

void screens_draw_item(void)
{
    CatalogItem *it = &s_item;
    char name[256], ver[32];
    dl_clean_title(it->title, name, sizeof name, ver, sizeof ver);

    int x0 = SIDEBAR_W + 40, y0 = 40;
    SDL_Rect cv = { x0, y0, 400, 508 };
    cover(cv, s_detail && s_detail->cover ? s_detail->cover : it->cover_url, 18);

    int tx = cv.x + cv.w + 48, tw = g_app.W - tx - 60, y = y0;
    ui_text_wrapped(g_font_big, tx, y, tw, 2, COLOR_TEXT, name);
    y += font_width(g_font_big, name) > tw ? 104 : 56;

    /* метки */
    int cx = tx;
    char buf[96];
    if (ver[0]) { snprintf(buf, sizeof buf, "%s%s", ver[0] >= '0' && ver[0] <= '9' ? "v" : "", ver); cx += ui_chip(cx, y, buf, COLOR_PANEL2, COLOR_TEXT) + 10; }
    if (it->cusa[0]) cx += ui_chip(cx, y, it->cusa, COLOR_PANEL2, COLOR_DIM) + 10;
    if (s_detail && s_detail->year[0]) cx += ui_chip(cx, y, s_detail->year, COLOR_PANEL2, COLOR_DIM) + 10;
    if (s_detail && s_detail->genre[0] && cx < tx + tw - 300) cx += ui_chip(cx, y, s_detail->genre, COLOR_PANEL2, COLOR_DIM) + 10;
    if (s_detail && s_detail->ru) cx += ui_chip(cx, y, "Русский", 0x1f3a2e, COLOR_OK) + 10;
    if (is_installed(it->cusa)) ui_chip(cx, y, "Установлено", COLOR_OK, 0x0e1014);
    y += 56;

    /* совместимость и место */
    int fw = s_detail ? fw_parse(s_detail->fw_min) : -1;
    bool ok = fw < 0 || fw <= fw_major() * 100 + fw_minor();
    /* на консоли: сама загрузка (если качаем сюда) + установка (если ставим сразу) */
    char dir[192];
    cfg_dl_dir(dir, sizeof dir);
    bool ext = vfs_is_net(dir) || !strncmp(dir, "/mnt/usb", 8);
    double gb = size_gb(it->size_text), need = gb * ((ext ? 0 : 1) + (g_cfg.manual_inst ? 0 : 1)),
           have = g_app.free_bytes / 1073741824.0;
    if (s_detail && s_detail->fw_min[0])
        ui_textf(tx, y, ok ? COLOR_DIM : COLOR_WARN, "Прошивка %s+ · у вас %s%s", s_detail->fw_min, fw_str(), ok ? "" : " — нужен бэкпорт, поищем в раздаче");   /* сайт пишет прошивку оригинала, бэкпорты в раздаче он не учитывает */
    else ui_text(tx, y, COLOR_DIM, "Прошивка не указана — файлы подберутся под вашу");
    y += 44;
    if (gb > 0 && need == 0) {
        char lab[96];
        vfs_store_label(dir, lab, sizeof lab);
        ui_textf(tx, y, COLOR_DIM, "%.1f ГБ скачается на %s", gb, lab);
        y += 72;
    } else if (gb > 0 && g_app.free_bytes >= 0) {
        ui_textf(tx, y, need < have ? COLOR_DIM : COLOR_ERR, "Нужно до %.1f ГБ  ·  свободно %.0f ГБ", need, have);
        ui_progress((SDL_Rect){ tx, y + 40, tw < 700 ? tw : 700, 8 }, have > 0 ? (float)(need / have) : 1,
                    need < have ? COLOR_ACCENT : COLOR_ERR, COLOR_PANEL2);
        y += 72;
    }

    if (s_detail_job) { ui_spinner(tx + 30, y + 40, COLOR_ACCENT); ui_footer("○ назад"); return; }

    if (s_detail && s_detail->voice_n) {
        char vs[160] = "";
        for (int i = 0; i < s_detail->voice_n; i++)
            snprintf(vs + strlen(vs), sizeof vs - strlen(vs), "%s%s", i ? ", " : "", s_detail->voices[i]);
        ui_textf(tx, y, COLOR_OK, "Русская озвучка в раздаче: %s — выбор при скачивании", vs);
        y += 48;
    }

    if (s_detail && s_detail->desc)
        ui_text_wrapped(g_font, tx, y, tw, 6, 0xc9ced8, s_detail->desc);

    /* скриншоты */
    if (s_detail && s_detail->shot_n) {
        int sw = (tw - 3 * 16) / 4, sh = sw * 9 / 16, sy = g_app.H - FOOTER_H - 120 - sh - 24;
        for (int i = 0; i < s_detail->shot_n; i++) cover((SDL_Rect){ tx + i * (sw + 16), sy, sw, sh }, s_detail->shots[i], 10);
    }

    /* кнопка */
    SDL_Rect btn = { tx, g_app.H - FOOTER_H - 104, 400, 68 };
    Download *d = download_for(it->title);
    const char *label = !ok ? "Прошивка ниже требуемой" : d && dl_state(d) != DL_ERROR && dl_state(d) != DL_DONE ? "Уже качается" : g_cfg.manual_inst ? "Скачать" : "Скачать и установить";
    ui_round(btn, 34, ok ? COLOR_ACCENT : COLOR_PANEL2);
    ui_text_center(btn.x + btn.w / 2, btn.y + 20, ok ? 0xffffff : COLOR_DIM, label);

    bool liked = wishlist_has(it);
    SDL_Rect like_btn = { btn.x + btn.w + 16, btn.y, 260, 68 };
    ui_round_outline(like_btn, 34, 2, liked ? COLOR_LIKE : 0x3b4252, liked ? COLOR_LIKE : COLOR_PANEL2);
    ui_text_center(like_btn.x + like_btn.w / 2, like_btn.y + 20, liked ? 0xffffff : COLOR_TEXT,
                   liked ? "♥ В списке" : "♡ Хочу поиграть");

    int hint_x = like_btn.x + like_btn.w + 22;
    int hint_w = g_app.W - 40 - hint_x;
    if (hint_w > 80) ui_clip_text(hint_x, btn.y + 24, hint_w, COLOR_DIM, "версия и бэкпорт подберутся под прошивку");

    const char *act = g_cfg.manual_inst ? "✕ скачать" : "✕ скачать и установить";
    const char *wact = liked ? "△ убрать из списка" : "△ хочу поиграть";
    char foot[160];
    snprintf(foot, sizeof foot, s_detail && s_detail->shot_n ? "%s     %s     □ скриншоты     ○ назад" : "%s     %s     ○ назад", act, wact);
    if (s_view < 0) ui_footer(foot);

    if (s_pick >= 0 && s_detail) {   /* окно выбора озвучки */
        ui_fill_a((SDL_Rect){ 0, 0, g_app.W, g_app.H }, 0x000000, 160);
        int n = s_detail->voice_n + 1, w = 820, h = 150 + n * 76;
        SDL_Rect r = { (g_app.W - w) / 2, (g_app.H - h) / 2, w, h };
        ui_round(r, 22, COLOR_PANEL);
        ui_text_f(g_font_big, r.x + 40, r.y + 32, COLOR_TEXT, "Озвучка");
        for (int i = 0; i < n; i++) {
            SDL_Rect row = { r.x + 28, r.y + 110 + i * 76, w - 56, 64 };
            if (i == s_pick) ui_round(row, 16, COLOR_ACCENT);
            ui_textf(row.x + 24, row.y + 16, i == s_pick ? 0xffffff : COLOR_TEXT, "%s",
                     i ? s_detail->voices[i - 1] : "Без русской озвучки (официальный патч)");
        }
        ui_footer("✕ скачать с этой озвучкой     ○ отмена");
    }

    /* скриншот на весь экран */
    if (s_view >= 0 && s_detail && s_view < s_detail->shot_n) {
        ui_fill((SDL_Rect){ 0, 0, g_app.W, g_app.H }, 0x000000);
        int h = g_app.H - FOOTER_H - 40, w = h * 16 / 9;
        if (w > g_app.W - 80) { w = g_app.W - 80; h = w * 9 / 16; }
        cover((SDL_Rect){ (g_app.W - w) / 2, 20, w, h }, s_detail->shots[s_view], 0);
        char hint[96];
        snprintf(hint, sizeof hint, "%d / %d     ← → листать     ○ закрыть", s_view + 1, s_detail->shot_n);
        ui_text_center(g_app.W / 2, g_app.H - FOOTER_H + 18, 0xb4bccb, hint);
    }
}

static void draw_files_pick(void)
{
    ui_fill_a((SDL_Rect){ 0, 0, g_app.W, g_app.H }, 0x000000, 160);
    int n = dl_file_count(s_fl), rows = 9, mw = 1300, rh = 64;
    SDL_Rect r = { (g_app.W - mw) / 2, 90, mw, 150 + rows * rh };
    ui_round(r, 22, COLOR_PANEL);
    double tot = 0;
    int cnt = 0;
    for (int i = 0; i < n; i++) if (s_fl_on[i]) { tot += dl_file_size(s_fl, i); cnt++; }
    ui_textf(r.x + 40, r.y + 30, COLOR_TEXT, "Какие файлы качать · выбрано %d из %d, %.2f ГБ", cnt, n, tot / 1073741824.0);
    if (s_fl_sel < s_fl_top) s_fl_top = s_fl_sel;
    if (s_fl_sel >= s_fl_top + rows) s_fl_top = s_fl_sel - rows + 1;
    for (int i = s_fl_top; i < n && i < s_fl_top + rows; i++) {
        SDL_Rect row = { r.x + 28, r.y + 96 + (i - s_fl_top) * rh, mw - 56, rh - 8 };
        if (i == s_fl_sel) ui_round(row, 14, COLOR_PANEL2);
        ui_round((SDL_Rect){ row.x + 18, row.y + 14, 28, 28 }, 8, s_fl_on[i] ? COLOR_ACCENT : COLOR_LINE);
        char sz[32];
        snprintf(sz, sizeof sz, "%.2f ГБ", dl_file_size(s_fl, i) / 1073741824.0);
        ui_clip_text(row.x + 64, row.y + 10, row.w - 260, i == s_fl_sel ? COLOR_TEXT : COLOR_DIM, dl_file_path(s_fl, i));
        ui_text_right(row.x + row.w - 20, row.y + 10, COLOR_DIM, sz);
    }
    ui_footer("✕ отметить     □ применить     ○ отмена");
}

/* Окно выбора файлов. true — клавиша съедена. */
static bool files_pick_key(int key)
{
    int n = dl_file_count(s_fl);
    if (key == SDLK_UP && s_fl_sel > 0) s_fl_sel--;
    else if (key == SDLK_DOWN && s_fl_sel + 1 < n) s_fl_sel++;
    else if (key == SDLK_RETURN && n) s_fl_on[s_fl_sel] = !s_fl_on[s_fl_sel];
    else if (key == SDLK_ESCAPE) s_fl = NULL;
    else if (key == SDLK_s) { if (dl_files_set(s_fl, s_fl_on)) { s_fl = NULL; app_status("Выбор файлов сохранён"); } }
    return true;
}

void screens_draw_downloads(void)
{
    int n = dl_count();
    ui_header("Загрузки", n ? NULL : NULL);
    if (!n) {
        empty_state("Загрузок нет", g_cfg.manual_inst ? "Откройте игру в каталоге и нажмите «Скачать»" : "Откройте игру в каталоге и нажмите «Скачать и установить»");
        ui_footer("L1 / R1 разделы");
        return;
    }
    int x = SIDEBAR_W + 40, w = g_app.W - x - 40, rh = 136, top = HEADER_H + 8;
    int vis = (g_app.H - top - FOOTER_H) / (rh + 16);
    if (g_app.sel < g_app.scroll) g_app.scroll = g_app.sel;
    if (g_app.sel >= g_app.scroll + vis) g_app.scroll = g_app.sel - vis + 1;
    for (int i = g_app.scroll; i < n && i < g_app.scroll + vis; i++) {
        Download *d = dl_get(i);
        SDL_Rect r = { x, top + (i - g_app.scroll) * (rh + 16), w, rh };
        bool sel = i == g_app.sel;
        ui_round(r, 18, sel ? COLOR_PANEL2 : COLOR_PANEL);
        if (sel) ui_round((SDL_Rect){ r.x, r.y + 20, 5, r.h - 40 }, 2, COLOR_ACCENT);
        SDL_Rect cv = { r.x + 20, r.y + 14, 84, 108 };
        if (!dl_cover(d)[0] || !ui_cover(dl_cover(d), cv, 10, sel ? COLOR_PANEL2 : COLOR_PANEL)) ui_round(cv, 10, COLOR_LINE);

        char name[256];
        dl_clean_title(dl_title(d), name, sizeof name, NULL, 0);
        int tx = cv.x + cv.w + 24, tw = r.w - (tx - r.x) - 220;
        ui_clip_text(tx, r.y + 20, tw, COLOR_TEXT, name);
        DlState st = dl_state(d);
        uint32_t sc = st == DL_ERROR ? COLOR_ERR : st == DL_DONE || st == DL_SEED ? COLOR_OK : COLOR_DIM;
        if (st == DL_ERROR) {   /* в ошибке совет, что делать: две строки вместо полосы прогресса */
            ui_text_wrapped(g_font, tx, r.y + 52, tw, 2, sc, dl_status(d));
            continue;
        }
        ui_clip_text(tx, r.y + 56, tw, sc, dl_status(d));
        float frac = st == DL_INSTALL ? dl_pct_install(d) / 100.0f : dl_progress(d);
        ui_progress((SDL_Rect){ tx, r.y + 102, tw, 8 }, frac,
                    st == DL_ERROR ? COLOR_ERR : st == DL_DONE || st == DL_SEED ? COLOR_OK : st == DL_INSTALL ? COLOR_WARN : COLOR_ACCENT, COLOR_LINE);

        char right[64] = "";
        double sp = dl_speed(d);
        if (sp > 0) {
            double left = (1.0 - dl_progress(d)) * dl_total(d) / sp;
            snprintf(right, sizeof right, "%.1f МБ/с · %d:%02d", sp / 1048576.0, (int)(left / 60), (int)left % 60);
        }
        char pct[16];
        snprintf(pct, sizeof pct, "%d%%", (int)(frac * 100));
        ui_text_right(r.x + r.w - 28, r.y + 22, st == DL_DONE ? COLOR_OK : COLOR_TEXT, pct);
        if (right[0]) ui_text_f(g_font_small, r.x + r.w - 28 - font_width(g_font_small, right), r.y + 94, COLOR_DIM, right);
    }
    if (s_fl) { draw_files_pick(); return; }
    ui_footer("✕ пауза / продолжить     □ файлы     △ удалить с файлами     L1 / R1 разделы");
}

void screens_draw_library(void)
{
    char sub[64];
    snprintf(sub, sizeof sub, "%d", s_lib ? s_lib->count : 0);
    ui_header("Установлено", s_lib ? sub : NULL);
    if (!s_lib) { ui_spinner(SIDEBAR_W + (g_app.W - SIDEBAR_W) / 2, g_app.H / 2, COLOR_ACCENT); ui_footer(""); return; }
    if (s_lib->denied) { empty_state("Список недоступен", "Нужен GoldHEN с поддержкой SDK"); ui_footer(""); return; }
    Grid g = grid_geom(0.92f);   /* иконки квадратные, чуть срезаем — два ряда с подписями */
    grid_scroll(&g, s_lib->count);
    for (int i = 0; i < s_lib->count; i++) {
        LibItem *it = &s_lib->items[i];
        char url[32], meta[48];
        snprintf(url, sizeof url, "app:%s", it->tid);
        snprintf(meta, sizeof meta, "%.1f ГБ  ·  %s", it->size / 1073741824.0, it->tid);
        bool del = !strcmp(it->tid, s_del_tid);
        const char *badge = !del ? NULL : s_del_job ? "Удаление…" : SDL_GetTicks() < s_del_until ? "Удалить?" : NULL;
        tile(&g, i, url, it->title, meta, badge, COLOR_ERR);
    }
    ui_footer("□ удалить игру     △ обновить список     L1 / R1 разделы");
}

void screens_draw_homebrew(void) { ui_header("Homebrew", NULL); }

/* ---- настройки ---- */

static FsUsb s_usb[8];
static int s_usb_n;

/* подготовка USB: 0 — ждём, 1 — первое нажатие, ждём подтверждения, 2 — идёт, 3 — готово, 4 — ошибка */
static UsbDisk s_disks[4];
static int s_disk_n, s_fmt_state, s_fmt_rc;
static volatile int s_fmt_pct;
static uint32_t s_confirm_until;
static Job *s_fmt_job;

static const UsbDisk *fmt_target(void)
{
    for (int i = 0; i < s_disk_n; i++) if (!s_disks[i].mounted) return &s_disks[i];
    return NULL;
}

void screens_settings_refresh(void)
{
    s_page = 0;
    s_scan_sel = -1;
    s_usb_n = fs_usb_list(s_usb, 8);
    if (s_fmt_state != 2) s_disk_n = usbdisk_list(s_disks, 4);
    if (s_fmt_state == 3 && s_usb_n > 0 && !fmt_target()) s_fmt_state = 0;   /* переподключили — диск уже в работе */
}

static void fmt_progress(void *ctx, int pct) { s_fmt_pct = pct; }

static void *fmt_job(void *arg)
{
    UsbDisk *d = arg;
    s_fmt_rc = usbdisk_format(d->dev, d->bytes, fmt_progress, NULL);
    free(d);
    return NULL;
}

static bool downloads_busy(void)
{
    for (int i = 0; i < dl_count(); i++) {
        DlState st = dl_state(dl_get(i));
        if (st != DL_DONE && st != DL_ERROR && st != DL_PAUSED) return true;
    }
    return false;
}

static void fmt_press(void)
{
    const UsbDisk *t = fmt_target();
    if (s_fmt_state == 2) return;
    if (!t) { app_error("Неподготовленный USB-диск не найден"); return; }
    if (downloads_busy()) { app_error("Сначала дождитесь окончания загрузок"); return; }
    if (s_fmt_state != 1 || SDL_GetTicks() > s_confirm_until) {
        s_fmt_state = 1;
        s_confirm_until = SDL_GetTicks() + 6000;   /* второе нажатие — в течение 6 секунд */
        return;
    }
    UsbDisk *copy = malloc(sizeof *copy);
    if (!copy) return;
    *copy = *t;
    s_fmt_pct = 0;
    s_fmt_state = 2;
    s_fmt_job = job_start(fmt_job, copy);
    if (!s_fmt_job) { s_fmt_state = 4; free(copy); }
}

void screens_settings_poll(void)
{
    if (s_net_job && !job_running(s_net_job)) { job_destroy(s_net_job); s_net_job = NULL; }
    if (s_scan_job && !job_running(s_scan_job)) {
        job_destroy(s_scan_job);
        s_scan_job = NULL;
        if (s_scan_n > 0 && s_page == 3) s_scan_sel = 0;
        else if (s_scan_n == 0) app_error("В сети не нашлось серверов %s — проверьте, что общий доступ включён", g_cfg.net[s_net_i].type == 2 ? "NFS" : "SMB");
        else if (s_scan_n < 0) app_error("Нет сети");
    }
    if (s_fmt_state == 1 && SDL_GetTicks() > s_confirm_until) s_fmt_state = 0;
    if (s_fmt_job && !job_running(s_fmt_job)) {
        job_destroy(s_fmt_job);
        s_fmt_job = NULL;
        s_fmt_state = s_fmt_rc == 0 ? 3 : 4;
        s_disk_n = usbdisk_list(s_disks, 4);
    }
}


static void *net_test_job(void *arg)
{
    (void)arg;
    s_net_state = vfs_net_test(s_net_i, s_net_msg, sizeof s_net_msg) ? 2 : 3;
    if (s_net_state == 2) snprintf(s_net_msg, sizeof s_net_msg, "Подключено, запись работает");
    return NULL;
}

static void *scan_job(void *arg)
{
    (void)arg;
    s_scan_n = net_scan_port(g_cfg.net[s_net_i].type == 2 ? 2049 : 445, s_scan_ip, 16);
    log_printf("net scan: %d", s_scan_n);
    return NULL;
}

static const int DOWN_OPT[] = { 0, 1024, 2048, 5120, 10240, 20480, 40960 };
static const int UP_OPT[] = { -1, 256, 512, 1024, 2048, 5120, 0 };
static const int CONN_OPT[] = { 5, 10, 20, 30, 40 };
static const int DLMAX_OPT[] = { 1, 2, 3, 4 };
static const int RATIO_OPT[] = { 0, 5, 10, 20, -1 };
static const int SEEDMIN_OPT[] = { 30, 60, 180, 720, 0 };
#define NOPT(a) ((int)(sizeof a / sizeof a[0]))

static int opt_next(const int *o, int n, int cur, int dir)
{
    int i = 0;
    for (int k = 0; k < n; k++) if (o[k] == cur) i = k;
    return o[(i + dir + n) % n];
}

static void rate_str(int kb, char *o, size_t n)
{
    if (kb == 0) snprintf(o, n, "Без ограничений");
    else if (kb < 0) snprintf(o, n, "Не раздавать");
    else if (kb < 1024) snprintf(o, n, "%d КБ/с", kb);
    else snprintf(o, n, "%d МБ/с", kb / 1024);
}

int screens_settings_rows(void) { return s_page == 2 ? NET_MAX : s_page == 3 ? 7 : s_page == 1 ? 10 : 8; }

bool screens_settings_back(void)
{
    if (!s_page) return false;
    if (s_net_state == 1 || s_scan_job) return true;   /* идёт проверка или поиск — они пишут в s_net_i */
    if (s_page == 3) { s_page = 2; g_app.sel = s_net_i; return true; }
    g_app.sel = s_page == 1 ? 4 : 5;
    s_page = 0;
    return true;
}

void screens_settings_toggle(int row, int dir)
{
    if (s_page == 1) {
        if (row == 0) g_cfg.bt_down = opt_next(DOWN_OPT, NOPT(DOWN_OPT), g_cfg.bt_down, dir);
        else if (row == 1) g_cfg.bt_up = opt_next(UP_OPT, NOPT(UP_OPT), g_cfg.bt_up, dir);
        else if (row == 2) g_cfg.bt_conns = opt_next(CONN_OPT, NOPT(CONN_OPT), g_cfg.bt_conns, dir);
        else if (row == 3) g_cfg.bt_dht = !g_cfg.bt_dht;
        else if (row == 4) g_cfg.bt_pex = !g_cfg.bt_pex;
        else if (row == 5) g_cfg.bt_utp = !g_cfg.bt_utp;
        else if (row == 6) g_cfg.bt_upnp = !g_cfg.bt_upnp;
        else if (row == 7) g_cfg.dl_max = opt_next(DLMAX_OPT, NOPT(DLMAX_OPT), g_cfg.dl_max, dir);
        else if (row == 8) g_cfg.seed_ratio = opt_next(RATIO_OPT, NOPT(RATIO_OPT), g_cfg.seed_ratio, dir);
        else g_cfg.seed_min = opt_next(SEEDMIN_OPT, NOPT(SEEDMIN_OPT), g_cfg.seed_min, dir);
        cfg_save();
        return;
    }
    if (s_page == 2) { if (dir > 0) { s_net_i = row; s_page = 3; g_app.sel = 0; s_net_state = 0; } return; }
    if (s_page == 3) {
        NetStore *ns = &g_cfg.net[s_net_i];
        if (s_net_state == 1 || s_scan_job) return;
        if (row == 6) {
            if (!ns->type) { ns->type = 1; cfg_save(); }   /* поиск без типа — значит SMB */
            s_scan_job = job_start(scan_job, NULL);
            return;
        }
        if (row == 0) { ns->type = (ns->type + dir + 3) % 3; cfg_save(); vfs_net_reset(s_net_i); s_net_state = 0; }
        else if (row == 5) {
            if (!ns->type || !ns->host[0] || !ns->path[0]) { app_error("Сначала выберите тип, сервер и путь"); return; }
            s_net_state = 1;
            s_net_job = job_start(net_test_job, NULL);
        } else if (dir > 0 && (ns->type == 1 || row < 3)) ime_open(IME_HOST + row - 1);
        return;
    }
    if (row == 2) { fmt_press(); return; }
    if (row == 3) { ime_open(IME_PK); return; }
    if (row == 4 || row == 5) { if (dir > 0) { s_page = row - 3; g_app.sel = 0; } return; }
    if (row == 0) {
        /* варианты: память консоли и подключённые USB */
        int cur = 0;
        for (int i = 0; i < s_usb_n; i++) if (!strcmp(g_cfg.dl_root, s_usb[i].path)) cur = i + 1;
        int next = (cur + dir + s_usb_n + 1) % (s_usb_n + 1);
        if (g_cfg.dl_dir[0]) { g_cfg.dl_dir[0] = 0; next = 0; }   /* своя папка из «Файлов» → по кругу с начала */
        if (next == 0) g_cfg.dl_root[0] = 0;
        else snprintf(g_cfg.dl_root, sizeof g_cfg.dl_root, "%s", s_usb[next - 1].path);
    } else if (row == 7) {
        if (upd_state() == UPD_AVAILABLE || upd_state() == UPD_ERROR) upd_download();
        if (upd_state() != UPD_DOWNLOADING) upd_check(false);
        return;
    } else if (row == 6) {
        g_cfg.debug = !g_cfg.debug;
    } else {   /* по кругу: ставить и удалять → ставить и оставлять → только скачивать */
        if (g_cfg.manual_inst) g_cfg.manual_inst = g_cfg.keep_pkg = false;
        else if (g_cfg.keep_pkg) g_cfg.manual_inst = true;
        else g_cfg.keep_pkg = true;
    }
    cfg_save();
}


static void gb_str(long long b, char *out, size_t n)
{
    if (b < 0) snprintf(out, n, "—");
    else snprintf(out, n, "%.1f ГБ", (double)b / 1073741824.0);
}

typedef struct { const char *label, *hint; char value[160]; uint32_t color; } SetRow;

static void draw_rows(SetRow *rows, int n, int x, int y, int w)
{
    int vis = (g_app.H - y - FOOTER_H) / 100, top = g_app.sel >= vis ? g_app.sel - vis + 1 : 0;   /* не влезли — листаем */
    for (int i = top; i < n && i < top + vis; i++) {
        SDL_Rect r = { x, y + (i - top) * 100, w, 88 };
        bool sel = g_app.sel == i;
        ui_round(r, 18, sel ? COLOR_PANEL2 : COLOR_PANEL);
        if (sel) ui_round((SDL_Rect){ r.x, r.y + 18, 5, r.h - 36 }, 2, COLOR_ACCENT);
        ui_text(r.x + 28, r.y + 14, COLOR_TEXT, rows[i].label);
        ui_text_f(g_font_small, r.x + 28, r.y + 52, COLOR_DIM, rows[i].hint);
        ui_text_right(r.x + r.w - 28, r.y + 28, rows[i].color ? rows[i].color : COLOR_ACCENT, rows[i].value);
    }
}

static const char *on_off(bool v) { return v ? "Включено" : "Выключено"; }

void screens_draw_settings(void)
{
    int x = SIDEBAR_W + 40, y = HEADER_H + 8, w = g_app.W - x - 40;
    SetRow rows[10];
    memset(rows, 0, sizeof rows);

    if (s_page == 1) {
        ui_header("Настройки", "Торрент-клиент");
        rows[0] = (SetRow){ "Скорость приёма", "Общий лимит на все загрузки", "", 0 };
        rows[1] = (SetRow){ "Скорость отдачи", "Сколько раздавать другим, пока качаем", "", 0 };
        rows[2] = (SetRow){ "Соединений с пирами", "Больше — быстрее, но выше нагрузка на сеть и роутер", "", 0 };
        rows[3] = (SetRow){ "DHT", "Поиск пиров без трекера", "", 0 };
        rows[4] = (SetRow){ "Обмен пирами (PeX)", "Пиры подсказывают друг другу новых пиров", "", 0 };
        rows[5] = (SetRow){ "uTP", "Соединения поверх UDP, бережнее к каналу", "", 0 };
        rows[6] = (SetRow){ "UPnP", "Открыть порт на роутере для входящих · после перезапуска", "", 0 };
        rate_str(g_cfg.bt_down, rows[0].value, sizeof rows[0].value);
        rate_str(g_cfg.bt_up, rows[1].value, sizeof rows[1].value);
        snprintf(rows[2].value, sizeof rows[2].value, "%d", g_cfg.bt_conns);
        snprintf(rows[3].value, sizeof rows[3].value, "%s", on_off(g_cfg.bt_dht));
        snprintf(rows[4].value, sizeof rows[4].value, "%s", on_off(g_cfg.bt_pex));
        snprintf(rows[5].value, sizeof rows[5].value, "%s", on_off(g_cfg.bt_utp));
        snprintf(rows[6].value, sizeof rows[6].value, "%s", on_off(g_cfg.bt_upnp));
        rows[7] = (SetRow){ "Качать одновременно", "Остальные загрузки ждут в очереди", "", 0 };
        rows[8] = (SetRow){ "Раздавать после загрузки", "До рейтинга: отдать столько, сколько скачали × N", "", 0 };
        rows[9] = (SetRow){ "Раздавать не дольше", "Раздача идёт, пока открыто приложение", "", 0 };
        snprintf(rows[7].value, sizeof rows[7].value, "%d", g_cfg.dl_max);
        if (g_cfg.bt_up < 0) snprintf(rows[8].value, sizeof rows[8].value, "Отдача выключена");
        else if (g_cfg.seed_ratio == 0) snprintf(rows[8].value, sizeof rows[8].value, "Нет");
        else if (g_cfg.seed_ratio < 0) snprintf(rows[8].value, sizeof rows[8].value, "Без предела");
        else snprintf(rows[8].value, sizeof rows[8].value, "До рейтинга %.1f", g_cfg.seed_ratio / 10.0);
        if (g_cfg.seed_min == 0) snprintf(rows[9].value, sizeof rows[9].value, "Без предела");
        else if (g_cfg.seed_min < 60) snprintf(rows[9].value, sizeof rows[9].value, "%d мин", g_cfg.seed_min);
        else snprintf(rows[9].value, sizeof rows[9].value, "%d ч", g_cfg.seed_min / 60);
        draw_rows(rows, 10, x, y, w);
        ui_footer("✕ / ← → изменить     ○ назад");
        return;
    }
    if (s_page == 2) {
        ui_header("Настройки", "Сетевые хранилища");
        for (int i = 0; i < NET_MAX; i++) {
            static const char *names[] = { "Хранилище 1", "Хранилище 2", "Хранилище 3", "Хранилище 4" };
            rows[i] = (SetRow){ names[i], "SMB или NFS: компьютер, NAS, диск в роутере", "", 0 };
            if (g_cfg.net[i].type) { char p[16]; snprintf(p, sizeof p, "net%d:/", i); vfs_store_label(p, rows[i].value, sizeof rows[i].value); }
            else { snprintf(rows[i].value, sizeof rows[i].value, "Не настроено"); rows[i].color = COLOR_DIM; }
            strncat(rows[i].value, "  ›", sizeof rows[i].value - strlen(rows[i].value) - 1);
        }
        draw_rows(rows, NET_MAX, x, y, w);
        ui_footer("✕ настроить     ○ назад");
        return;
    }
    if (s_page == 3) {
        static const char *types[] = { "Выключено", "SMB (Windows, NAS, macOS)", "NFS" };
        const NetStore *ns = &g_cfg.net[s_net_i];
        bool smb = ns->type == 1;
        char sub[48];
        snprintf(sub, sizeof sub, "Хранилище %d", s_net_i + 1);
        ui_header("Настройки", sub);
        rows[0] = (SetRow){ "Тип", "Выключено — убрать хранилище", "", 0 };
        rows[1] = (SetRow){ "Сервер", "IP-адрес компьютера или NAS, например 192.168.1.10", "", 0 };
        rows[2] = (SetRow){ "Путь", smb ? "Имя общей папки и подпапка: games/ps4" : "Экспорт NFS: /volume1/games", "", 0 };
        rows[3] = (SetRow){ "Пользователь", "Пусто — гостевой доступ", "", 0 };
        rows[4] = (SetRow){ "Пароль", "Хранится на консоли в config.txt", "", 0 };
        rows[5] = (SetRow){ "Проверить подключение", "Подключиться и записать пробный файл", "", 0 };
        rows[6] = (SetRow){ "Найти сервер в сети", smb ? "Компьютеры и NAS с общими папками (SMB)" : "Серверы NFS в вашей сети", "", 0 };
        snprintf(rows[6].value, sizeof rows[6].value, "%s", s_scan_job ? "Ищу… до 5 с" : "›");
        snprintf(rows[0].value, sizeof rows[0].value, "%s", types[ns->type]);
        snprintf(rows[1].value, sizeof rows[1].value, "%s", ns->host[0] ? ns->host : "Не задан");
        snprintf(rows[2].value, sizeof rows[2].value, "%s", ns->path[0] ? ns->path : "Не задан");
        snprintf(rows[3].value, sizeof rows[3].value, "%s", !smb ? "Только для SMB" : ns->user[0] ? ns->user : "Гость");
        snprintf(rows[4].value, sizeof rows[4].value, "%s", !smb ? "Только для SMB" : ns->pass[0] ? "Задан" : "Не задан");
        if (s_net_state == 1) snprintf(rows[5].value, sizeof rows[5].value, "Проверяю…");
        else if (s_net_state) { snprintf(rows[5].value, sizeof rows[5].value, "%s", s_net_msg); rows[5].color = s_net_state == 2 ? COLOR_OK : COLOR_ERR; }
        draw_rows(rows, 7, x, y, w);
        if (s_scan_sel >= 0) {   /* найденные серверы */
            ui_fill_a((SDL_Rect){ 0, 0, g_app.W, g_app.H }, 0x000000, 160);
            int vis = s_scan_n < 8 ? s_scan_n : 8, top = s_scan_sel >= vis ? s_scan_sel - vis + 1 : 0, mw = 760, mh = 130 + vis * 70;
            SDL_Rect r = { (g_app.W - mw) / 2, (g_app.H - mh) / 2, mw, mh };
            ui_round(r, 22, COLOR_PANEL);
            ui_textf(r.x + 40, r.y + 32, COLOR_TEXT, "Найдено серверов: %d", s_scan_n);
            for (int i = top; i < s_scan_n && i < top + vis; i++) {
                SDL_Rect row = { r.x + 28, r.y + 100 + (i - top) * 70, mw - 56, 60 };
                if (i == s_scan_sel) ui_round(row, 16, COLOR_ACCENT);
                ui_text(row.x + 24, row.y + 13, i == s_scan_sel ? 0xffffff : COLOR_TEXT, s_scan_ip[i]);
            }
            ui_footer("✕ выбрать     ○ закрыть");
            return;
        }
        ui_footer("✕ изменить     ← → тип     ○ назад");
        return;
    }

    ui_header("Настройки", NULL);
    char fr[32];
    SetRow *wr = &rows[0];
    if (g_cfg.dl_dir[0]) {
        char lab[96];
        vfs_store_label(g_cfg.dl_dir, lab, sizeof lab);
        const char *rel = vfs_is_net(g_cfg.dl_dir) ? strchr(g_cfg.dl_dir, '/') : g_cfg.dl_dir;
        snprintf(wr->value, sizeof wr->value, "%s · %s", lab, rel ? rel : g_cfg.dl_dir);
    } else if (!g_cfg.dl_root[0]) {
        gb_str(g_app.free_bytes, fr, sizeof fr);
        snprintf(wr->value, sizeof wr->value, "Память консоли · свободно %s", fr);
    } else {
        long long b = -1;
        const char *type = "";
        for (int i = 0; i < s_usb_n; i++) if (!strcmp(s_usb[i].path, g_cfg.dl_root)) { b = s_usb[i].free_bytes; type = s_usb[i].fstype; }
        gb_str(b, fr, sizeof fr);
        if (b < 0) snprintf(wr->value, sizeof wr->value, "USB %s · не подключён", g_cfg.dl_root);
        else snprintf(wr->value, sizeof wr->value, "USB %s (%s) · свободно %s", g_cfg.dl_root, type, fr);
    }
    SetRow *fm = &rows[2];
    const UsbDisk *t = fmt_target();
    if (s_fmt_state == 2) snprintf(fm->value, sizeof fm->value, "Форматирование… %d%%", s_fmt_pct);
    else if (s_fmt_state == 3) { snprintf(fm->value, sizeof fm->value, "Готово — выньте и вставьте диск"); fm->color = COLOR_OK; }
    else if (s_fmt_state == 4) { snprintf(fm->value, sizeof fm->value, "Не получилось (код %d)", s_fmt_rc); fm->color = COLOR_ERR; }
    else if (!t) snprintf(fm->value, sizeof fm->value, s_usb_n ? "Диск готов к работе" : "Диск не подключён");
    else if (s_fmt_state == 1) { snprintf(fm->value, sizeof fm->value, "Все данные на %.1f ГБ сотрутся — ✕ ещё раз", (double)t->bytes / 1073741824.0); fm->color = COLOR_ERR; }
    else { snprintf(fm->value, sizeof fm->value, "Диск %.1f ГБ — стереть и сделать exFAT", (double)t->bytes / 1073741824.0); fm->color = COLOR_TEXT; }
    if (!fm->color) fm->color = COLOR_TEXT;

    rows[0].label = "Куда качать"; rows[0].hint = "Память консоли, USB или любая папка — □ в «Файлах»";
    rows[1].label = "После загрузки"; rows[1].hint = "«Только скачать» — ставить потом: ✕ в «Загрузках» или □ в «Файлах»";
    snprintf(rows[1].value, sizeof rows[1].value, "%s", g_cfg.manual_inst ? "Только скачать" :
             g_cfg.keep_pkg ? "Установить, PKG оставить" : "Установить, PKG удалить");
    rows[2].label = "Подготовить USB-диск";
    rows[2].hint = t && s_fmt_state < 2 ? "Консоль не видит этот диск — формат не подходит" : "Форматирование в exFAT прямо на консоли";
    rows[3].label = "Ключ rutracker"; rows[3].hint = "qBittorrent → Трекеры → bt.t-ru.org/ann?pk=… — часть после «pk=»";
    snprintf(rows[3].value, sizeof rows[3].value, "%s", g_cfg.rt_pk[0] ? "Задан" : "Не задан — анонимно");
    rows[4].label = "Торрент-клиент"; rows[4].hint = "Скорость, соединения, DHT, PeX, uTP, UPnP";
    rate_str(g_cfg.bt_down, rows[4].value, sizeof rows[4].value);
    snprintf(rows[4].value + strlen(rows[4].value), sizeof rows[4].value - strlen(rows[4].value), " · %d соед.  ›", g_cfg.bt_conns);
    rows[5].label = "Сетевые хранилища"; rows[5].hint = "Компьютер, NAS или диск в роутере (SMB / NFS) — в «Файлах» и для загрузок";
    int nn = 0;
    for (int i = 0; i < NET_MAX; i++) nn += g_cfg.net[i].type != 0;
    snprintf(rows[5].value, sizeof rows[5].value, nn ? "Подключено: %d  ›" : "Нет  ›", nn);
    rows[6].label = "Режим отладки"; rows[6].hint = "Управление и файлы приложения с компьютера по сети (порт 8787)";
    snprintf(rows[6].value, sizeof rows[6].value, "%s", g_cfg.debug ? "Включён" : "Выключен");
    /* прошивка, память и версия уже есть в боковой панели — их место заняло обновление */
    rows[7].label = "Обновление приложения"; rows[7].hint = "Скачивается в /data/pkg — ставить: меню GoldHEN → Package Installer";
    upd_text(rows[7].value, sizeof rows[7].value);
    UpdState us = upd_state();
    rows[7].color = us == UPD_AVAILABLE || us == UPD_DONE ? COLOR_OK : us == UPD_ERROR ? COLOR_ERR : 0;
    draw_rows(rows, 8, x, y, w);
    ui_footer("✕ / ← → изменить     L1 / R1 разделы");
}

static void start_download(const char *voice)
{
    const char *tor = s_detail ? s_detail->torrent : NULL;
    if (!tor || !tor[0]) { app_error("У этой раздачи нет торрент-ссылки"); return; }
    Download *d = download_for(s_item.title);
    if (d && dl_state(d) != DL_ERROR && dl_state(d) != DL_DONE) { app_status("Уже в загрузках"); return; }
    if (dl_add(tor, s_item.title, s_detail->cover ? s_detail->cover : s_item.cover_url, voice)) app_status("Добавлено в загрузки");
    else app_error("Очередь переполнена");
    g_app.screen = SCREEN_DOWNLOADS;
    g_app.sel = dl_count() - 1;
}

bool screens_fullscreen(void) { return g_app.screen == SCREEN_ITEM && s_view >= 0; }

/* ---- клавиши экранов с сеткой; true — обработано ---- */

bool screens_key(int key)
{
    Screen s = g_app.screen;
    if (g_app.ime_open) return true;

    if (s == SCREEN_CATALOG) {
        int n = g_app.cat ? g_app.cat->count : 0;
        int cur_p = g_app.cat ? g_app.cat->page : 1;
        int tot_p = g_app.cat && g_app.cat->total_pages > 0 ? g_app.cat->total_pages : 1;

        if (s_pg_jump) {
            if (key == SDLK_LEFT && s_pg_jump_val > 1) s_pg_jump_val--;
            else if (key == SDLK_RIGHT && s_pg_jump_val < tot_p) s_pg_jump_val++;
            else if (key == SDLK_UP || key == SDLK_PAGEDOWN) {
                s_pg_jump_val += 10;
                if (s_pg_jump_val > tot_p) s_pg_jump_val = tot_p;
            } else if (key == SDLK_DOWN || key == SDLK_PAGEUP) {
                s_pg_jump_val -= 10;
                if (s_pg_jump_val < 1) s_pg_jump_val = 1;
            } else if (key == SDLK_RETURN) {
                int target = s_pg_jump_val;
                s_pg_jump = false;
                load_catalog(s_cat_idx, target);
            } else if (key == SDLK_ESCAPE) {
                s_pg_jump = false;
            }
            return true;
        }

        if (key == SDLK_PAGEUP && g_app.cat && cur_p > 1 && !g_app.job) {
            load_catalog(s_cat_idx, cur_p - 1);
            return true;
        }
        if (key == SDLK_PAGEDOWN && g_app.cat && cur_p < tot_p && !g_app.job) {
            load_catalog(s_cat_idx, cur_p + 1);
            return true;
        }

        if (s_cat_focus == 1) {
            if (key == SDLK_LEFT && s_cat_hover > 0) { s_cat_hover--; return true; }
            if (key == SDLK_RIGHT && s_cat_hover + 1 < cat_count()) { s_cat_hover++; return true; }
            if (key == SDLK_DOWN || key == SDLK_ESCAPE) {
                s_cat_focus = 0;
                s_cat_hover = s_cat_idx;
                return true;
            }
            if (key == SDLK_RETURN && !g_app.job) { load_catalog(s_cat_hover, 1); return true; }
            if (key == SDLK_t && !g_app.job) { load_catalog(s_cat_hover, 1); return true; }
            if (key == SDLK_s) { g_app.screen = SCREEN_SEARCH; g_app.sel = 0; ime_open(IME_SEARCH); return true; }
            return true;
        }

        if (s_cat_focus == 2) {
            PgBtn btns[16];
            int cnt = build_pg_buttons(cur_p, tot_p, btns, 16);
            if (s_pg_sel < 0 || s_pg_sel >= cnt) s_pg_sel = pg_find_cur_idx(btns, cnt, cur_p);
            if (key == SDLK_LEFT)  { s_pg_sel = pg_step(btns, cnt, s_pg_sel, -1); return true; }
            if (key == SDLK_RIGHT) { s_pg_sel = pg_step(btns, cnt, s_pg_sel, 1); return true; }
            if (key == SDLK_UP || key == SDLK_ESCAPE) { s_cat_focus = 0; return true; }
            if (key == SDLK_RETURN && !g_app.job) {
                PgBtn *b = &btns[s_pg_sel];
                if (b->type == PG_JUMP && tot_p > 1) {
                    s_pg_jump = true;
                    s_pg_jump_val = cur_p;
                } else if (b->enabled && b->page >= 1 && b->page <= tot_p && b->page != cur_p) {
                    load_catalog(s_cat_idx, b->page);
                }
                return true;
            }
            if (key == SDLK_s) { g_app.screen = SCREEN_SEARCH; g_app.sel = 0; ime_open(IME_SEARCH); return true; }
            return true;
        }

        if (key == SDLK_UP && (n == 0 || g_app.sel < COLS)) {
            s_cat_focus = 1;
            s_cat_hover = s_cat_idx;
            return true;
        }
        if (n > 0 && grid_nav(key, n)) return true;
        if (key == SDLK_DOWN && g_app.cat) {
            PgBtn btns[16];
            int cnt = build_pg_buttons(cur_p, tot_p, btns, 16);
            s_pg_sel = pg_find_cur_idx(btns, cnt, cur_p);
            s_cat_focus = 2;
            return true;
        }
        if (key == SDLK_RETURN && n) { open_item(&g_app.cat->items[g_app.sel], SCREEN_CATALOG); return true; }
        if (key == SDLK_t) {
            if (n > 0) wishlist_toggle(&g_app.cat->items[g_app.sel]);
            else if (!g_app.job) load_catalog(s_cat_idx, cur_p);
            return true;
        }
        if (key == SDLK_s) { g_app.screen = SCREEN_SEARCH; g_app.sel = 0; ime_open(IME_SEARCH); return true; }
        return false;
    }
    if (s == SCREEN_DOWNLOADS) {
        if (s_fl) {
            bool gone = true;   /* загрузку могли удалить */
            for (int i = 0; i < dl_count(); i++) gone &= dl_get(i) != s_fl;
            if (gone) s_fl = NULL;
            else return files_pick_key(key);
        }
        if (key == SDLK_s && dl_count()) {
            Download *d = dl_get(g_app.sel);
            if (!d || !dl_file_count(d)) { app_error("Торрент ещё не получен — подождите"); return true; }
            s_fl = d; s_fl_sel = s_fl_top = 0;
            dl_files_get(d, s_fl_on);
            return true;
        }
        return false;
    }
    if (s == SCREEN_WISHLIST) {
        int n = wishlist_count();
        if (n > 0 && g_app.sel >= n) g_app.sel = n - 1;
        if (grid_nav(key, n)) return true;
        if (key == SDLK_RETURN && n) {
            const CatalogItem *it = wishlist_get(g_app.sel);
            if (it) open_item(it, SCREEN_WISHLIST);
            return true;
        }
        if (key == SDLK_t && n) {
            wishlist_remove_at(g_app.sel);
            int nn = wishlist_count();
            if (g_app.sel >= nn) g_app.sel = nn > 0 ? nn - 1 : 0;
            return true;
        }
        if (key == SDLK_s) { g_app.screen = SCREEN_SEARCH; g_app.sel = 0; ime_open(IME_SEARCH); return true; }
        return false;
    }
    if (s == SCREEN_SEARCH) {
        int n = g_app.search ? g_app.search->count : 0;
        if (grid_nav(key, n)) return true;
        if (key == SDLK_RETURN && n) { open_item(&g_app.search->items[g_app.sel], SCREEN_SEARCH); return true; }
        if (key == SDLK_RETURN || key == SDLK_s) { ime_open(IME_SEARCH); return true; }
        if (key == SDLK_t) {
            if (n > 0) wishlist_toggle(&g_app.search->items[g_app.sel]);
            else start_search("classics");   /* PS1/PS2, уже собранные в PKG для PS4 */
            return true;
        }
        return false;
    }
    if (s == SCREEN_ITEM) {
        if (s_view >= 0) {   /* просмотр скриншотов */
            int n = s_detail ? s_detail->shot_n : 0;
            if (key == SDLK_LEFT && n) s_view = (s_view + n - 1) % n;
            else if (key == SDLK_RIGHT && n) s_view = (s_view + 1) % n;
            else if (key == SDLK_ESCAPE || key == SDLK_RETURN || key == SDLK_s) s_view = -1;
            return true;
        }
        if (s_pick >= 0) {
            int n = s_detail ? s_detail->voice_n + 1 : 1;
            if (key == SDLK_UP) s_pick = (s_pick + n - 1) % n;
            else if (key == SDLK_DOWN) s_pick = (s_pick + 1) % n;
            else if (key == SDLK_ESCAPE) s_pick = -1;
            else if (key == SDLK_RETURN) { start_download(s_pick ? s_detail->voices[s_pick - 1] : ""); s_pick = -1; }
            return true;
        }
        if (key == SDLK_ESCAPE) { g_app.screen = g_app.item_from; return true; }
        if (key == SDLK_t) { wishlist_toggle(&s_item); return true; }
        if (key == SDLK_s && s_detail && s_detail->shot_n && !s_detail_job) { s_view = 0; return true; }
        if (key == SDLK_RETURN && !s_detail_job) {
            if (s_detail && s_detail->voice_n) s_pick = 0;   /* сначала спросим про озвучку */
            else start_download("");
        }
        return true;
    }
    if (s == SCREEN_SETTINGS && s_page == 3 && s_scan_sel >= 0) {
        if (key == SDLK_UP && s_scan_sel > 0) s_scan_sel--;
        else if (key == SDLK_DOWN && s_scan_sel + 1 < s_scan_n) s_scan_sel++;
        else if (key == SDLK_ESCAPE) s_scan_sel = -1;
        else if (key == SDLK_RETURN) {
            NetStore *ns = &g_cfg.net[s_net_i];
            snprintf(ns->host, sizeof ns->host, "%s", s_scan_ip[s_scan_sel]);
            cfg_save();
            vfs_net_reset(s_net_i);
            s_net_state = 0;
            s_scan_sel = -1;
            g_app.sel = ns->path[0] ? 5 : 2;   /* дальше — путь или сразу проверка */
            app_status("Сервер %s — %s", ns->host, ns->path[0] ? "можно проверить подключение" : "укажите общую папку в «Путь»");
        }
        return true;
    }
    if (s == SCREEN_LIBRARY) {
        int n = s_lib ? s_lib->count : 0;
        if (grid_nav(key, n)) return true;
        if (key == SDLK_t) { screens_start_library(); return true; }
        if (key == SDLK_s) { lib_delete_press(); return true; }
        return false;
    }
    return false;
}

void ui_draw_screen(void)
{
    switch (g_app.screen) {
    case SCREEN_CATALOG:   screens_draw_catalog(); break;
    case SCREEN_SEARCH:    screens_draw_search(); break;
    case SCREEN_WISHLIST:  screens_draw_wishlist(); break;
    case SCREEN_ITEM:      screens_draw_item(); break;
    case SCREEN_DOWNLOADS: screens_draw_downloads(); break;
    case SCREEN_LIBRARY:   screens_draw_library(); break;
    case SCREEN_SETTINGS:  screens_draw_settings(); break;
    case SCREEN_FILES:     files_draw(); break;
    default: break;
    }
}

const char *screens_detail_torrent(void) { return s_detail ? s_detail->torrent : NULL; }
const char *screens_current_title(void) { return s_item.title ? s_item.title : "Игра"; }
