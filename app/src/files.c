#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <SDL.h>

#include "app.h"
#include "files.h"
#include "dl.h"
#include "screens.h"
#include "ui/ui.h"
#include "sys/vfs.h"
#include "sys/job.h"
#include "sys/config.h"
#include "sys/log.h"
#include "install/install.h"

#define MAX_ENT 1024
#define ROW 64

enum { A_OPEN, A_INSTALL, A_DLHERE, A_MKDIR, A_RENAME, A_COPY, A_CUT, A_PASTE, A_DELETE };
static const char *A_NAME[] = { "Открыть", "Установить", "Качать сюда по умолчанию", "Создать папку",
                                "Переименовать", "Копировать", "Вырезать", "Вставить сюда", "Удалить" };

static char s_cwd[384];            /* "" — список хранилищ */
static VfsRoot s_roots[8];
static int s_root_n;
static VfsEnt *s_ent;
static int s_n, s_sel, s_top;
static long long s_free = -1;

static Job *s_job;
static volatile int s_busy;        /* 0 — свободно, 1 — читаем папку, 2 — операция */
static char s_op[96];              /* что делаем — для полосы прогресса */
static volatile long long s_done, s_total;
static volatile bool s_stop;
static char s_err[512];
static char s_back[128];           /* из какой папки вышли наверх — встать на неё */
static bool s_relist;              /* после операции перечитать папку */
static char s_done_msg[200];       /* итог фоновой операции для вывода из главного потока */
static bool s_done_err;

static char s_clip[384];
static bool s_clip_cut;

static int s_menu[10], s_menu_n, s_menu_sel = -1;   /* -1 — меню закрыто */
static unsigned s_del_until;       /* «Удалить» — второе нажатие в течение 5 с */

/* ---------- фоновые задачи ---------- */

typedef struct { int act; char a[384], b[384]; } Op;

static void progress(void *ctx, long long done, long long total) { s_done = done; s_total = total; }
static void inst_progress(void *ud, int pct) { s_done = pct; s_total = 100; }

static void *list_job(void *arg)
{
    (void)arg;
    if (!s_cwd[0]) { s_root_n = vfs_roots(s_roots, 8); s_n = 0; return NULL; }
    int n = vfs_list(s_cwd, s_ent, MAX_ENT, s_err, sizeof s_err);
    s_n = n < 0 ? 0 : n;
    s_free = vfs_free(s_cwd);
    return NULL;
}


static void *op_job(void *arg)
{
    Op *o = arg;
    bool ok = true;
    s_err[0] = 0;
    switch (o->act) {
    case A_MKDIR:  ok = vfs_mkdir(o->a, s_err, sizeof s_err); break;
    case A_RENAME: ok = vfs_rename(o->a, o->b, s_err, sizeof s_err); break;
    case A_DELETE: ok = vfs_remove(o->a, s_err, sizeof s_err); break;
    case A_PASTE:
        if (o->b[0] == 'm' && !vfs_rename(o->a, o->b + 1, NULL, 0)) {   /* перенос: сначала дёшево, переименованием */
            ok = vfs_copy(o->a, o->b + 1, progress, NULL, &s_stop, s_err, sizeof s_err) && vfs_remove(o->a, s_err, sizeof s_err);
        } else if (o->b[0] == 'c') ok = vfs_copy(o->a, o->b + 1, progress, NULL, &s_stop, s_err, sizeof s_err);
        break;
    case A_INSTALL: {
        int rc = inst_install(o->a, inst_progress, NULL);
        if (rc) { ok = false; snprintf(s_err, sizeof s_err, "%s", inst_strerror(rc)); }
        break;
    }
    }
    if (ok) { snprintf(s_done_msg, sizeof s_done_msg, "%s", o->act == A_INSTALL ? "Установлено" : "Готово"); s_done_err = false; }
    else { snprintf(s_done_msg, sizeof s_done_msg, "%s", s_err[0] ? s_err : "Не получилось"); s_done_err = true; }
    free(o);
    return NULL;
}

static bool start(void *(*fn)(void *), void *arg, int busy)
{
    if (s_job) { app_error("Подождите, идёт другая операция"); free(arg); return false; }
    s_busy = busy;
    s_done = s_total = 0;
    s_stop = false;
    if (busy == 2) { s_done_msg[0] = 0; s_done_err = false; }
    s_job = job_start(fn, arg);
    return true;
}

static void relist(void) { s_err[0] = 0; start(list_job, NULL, 1); }

static void op(int act, const char *a, const char *b, const char *what)
{
    Op *o = calloc(1, sizeof *o);
    if (!o) return;
    o->act = act;
    snprintf(o->a, sizeof o->a, "%s", a);
    snprintf(o->b, sizeof o->b, "%s", b ? b : "");
    snprintf(s_op, sizeof s_op, "%s", what);
    if (start(op_job, o, 2)) s_relist = act != A_INSTALL;
}

void files_poll(void)
{
    if (!s_job || job_running(s_job)) return;
    job_destroy(s_job);
    s_job = NULL;
    int was = s_busy;
    s_busy = 0;
    if (was == 1) { if (s_sel >= (s_cwd[0] ? s_n : s_root_n)) s_sel = 0; }
    if (was == 2) {
        if (s_done_msg[0]) {
            if (s_done_err) app_error("%s", s_done_msg);
            else app_status("%s", s_done_msg);
            s_done_msg[0] = 0;
        }
        if (s_relist) { s_relist = false; relist(); }
    }
}

void files_open(void)
{
    if (!s_ent) s_ent = calloc(MAX_ENT, sizeof *s_ent);
    if (!s_busy) relist();
}

/* ---------- выбранный элемент ---------- */

static int count(void) { return s_cwd[0] ? s_n : s_root_n; }

static void sel_path(char *out, int sz)
{
    if (!s_cwd[0]) snprintf(out, (size_t)sz, "%s", s_roots[s_sel].path);
    else vfs_join(s_cwd, s_ent[s_sel].name, out, sz);
}

static bool sel_dir(void) { return !s_cwd[0] || (s_sel < s_n && s_ent[s_sel].dir); }

static bool is_pkg(const char *name)
{
    size_t n = strlen(name);
    return n > 4 && !strcasecmp(name + n - 4, ".pkg");
}

static void go(const char *path)
{
    snprintf(s_cwd, sizeof s_cwd, "%s", path);
    s_sel = s_top = 0;
    s_n = 0;
    relist();
}

static void go_up(void)
{
    bool at_root = false;
    for (int i = 0; i < s_root_n; i++) if (!strcmp(s_cwd, s_roots[i].path)) at_root = true;
    char up[384], cur[128];
    snprintf(cur, sizeof cur, "%s", vfs_basename(s_cwd));
    if (at_root) up[0] = 0; else vfs_parent(s_cwd, up, sizeof up);
    go(up);
    snprintf(s_back, sizeof s_back, "%s", cur);
}

/* ---------- меню ---------- */

static void menu_open(void)
{
    s_menu_n = 0;
    bool any = count() > 0;
    if (any && sel_dir()) s_menu[s_menu_n++] = A_OPEN;
    if (any && s_cwd[0] && !sel_dir() && is_pkg(s_ent[s_sel].name)) s_menu[s_menu_n++] = A_INSTALL;
    if (any && sel_dir()) s_menu[s_menu_n++] = A_DLHERE;
    if (s_cwd[0]) {   /* сначала действия с выбранным, потом с папкой */
        if (any) {
            s_menu[s_menu_n++] = A_RENAME;
            s_menu[s_menu_n++] = A_COPY;
            s_menu[s_menu_n++] = A_CUT;
            s_menu[s_menu_n++] = A_DELETE;
        }
        s_menu[s_menu_n++] = A_MKDIR;
        if (s_clip[0]) s_menu[s_menu_n++] = A_PASTE;
    }
    s_menu_sel = s_menu_n ? 0 : -1;
    s_del_until = 0;
}

static bool installing(void)
{
    for (int i = 0; i < dl_count(); i++) if (dl_state(dl_get(i)) == DL_INSTALL) return true;
    return false;
}

static void menu_do(int act)
{
    char p[384];
    if (count()) sel_path(p, sizeof p); else p[0] = 0;
    int prev_sel = s_menu_sel;
    s_menu_sel = -1;
    switch (act) {
    case A_OPEN: go(p); break;
    case A_INSTALL:
        if (installing()) { app_error("Сейчас идёт установка из «Загрузок» — дождитесь её"); break; }
        op(A_INSTALL, p, NULL, "Установка");
        break;
    case A_DLHERE:
        snprintf(g_cfg.dl_dir, sizeof g_cfg.dl_dir, "%s", p);
        cfg_save();
        app_status("Новые загрузки пойдут сюда");
        break;
    case A_MKDIR: screens_ime_files(true, ""); break;
    case A_RENAME: screens_ime_files(false, s_ent[s_sel].name); break;
    case A_COPY: case A_CUT:
        snprintf(s_clip, sizeof s_clip, "%s", p);
        s_clip_cut = act == A_CUT;
        app_status("%s: %s — откройте папку и выберите «Вставить сюда»", act == A_CUT ? "Вырезано" : "Скопировано", vfs_basename(p));
        break;
    case A_PASTE: {
        char to[384], mode[390];
        vfs_join(s_cwd, vfs_basename(s_clip), to, sizeof to);
        if (!strcmp(to, s_clip)) { app_error("Файл уже здесь"); break; }
        size_t cl = strlen(s_clip);
        if (!strncmp(s_cwd, s_clip, cl) && (s_cwd[cl] == '/' || !s_cwd[cl])) { app_error("Нельзя вставить папку саму в себя"); break; }
        snprintf(mode, sizeof mode, "%c%s", s_clip_cut ? 'm' : 'c', to);
        char what[160];
        snprintf(what, sizeof what, "%s %s", s_clip_cut ? "Перенос" : "Копирование", vfs_basename(s_clip));
        op(A_PASTE, s_clip, mode, what);
        if (s_clip_cut) s_clip[0] = 0;
        break;
    }
    case A_DELETE:
        if (!s_del_until || (int32_t)(SDL_GetTicks() - s_del_until) >= 0) {   /* первое нажатие — предупреждение, меню остаётся */
            s_del_until = SDL_GetTicks() + 5000;
            s_menu_sel = prev_sel;
            return;
        }
        s_del_until = 0;
        op(A_DELETE, p, NULL, "Удаление");
        break;
    }
}

void files_ime_done(bool mkdir, const char *text)
{
    if (!text[0] || strchr(text, '/') || strchr(text, '\\')) { if (text[0]) app_error("Имя без / и \\"); return; }
    char p[384];
    vfs_join(s_cwd, text, p, sizeof p);
    if (mkdir) { op(A_MKDIR, p, NULL, "Создание папки"); return; }
    char from[384];
    sel_path(from, sizeof from);
    op(A_RENAME, from, p, "Переименование");
}

/* ---------- клавиши ---------- */

bool files_key(int key)
{
    if (s_busy == 2) {
        if (key == SDLK_ESCAPE) { s_stop = true; app_status("Останавливаю…"); }
        return true;
    }
    if (s_menu_sel >= 0) {
        if (key == SDLK_UP) { s_menu_sel = (s_menu_sel + s_menu_n - 1) % s_menu_n; s_del_until = 0; }
        else if (key == SDLK_DOWN) { s_menu_sel = (s_menu_sel + 1) % s_menu_n; s_del_until = 0; }
        else if (key == SDLK_ESCAPE || key == SDLK_s) s_menu_sel = -1;
        else if (key == SDLK_RETURN) menu_do(s_menu[s_menu_sel]);
        return true;
    }
    if (s_busy == 1) return key != SDLK_ESCAPE || s_cwd[0];
    int n = count();
    if (key == SDLK_UP && s_sel > 0) s_sel--;
    else if (key == SDLK_DOWN && s_sel + 1 < n) s_sel++;
    else if (key == SDLK_PAGEUP) s_sel = s_sel > 10 ? s_sel - 10 : 0;
    else if (key == SDLK_PAGEDOWN && n) s_sel = s_sel + 10 < n ? s_sel + 10 : n - 1;
    else if (key == SDLK_t) relist();
    else if (key == SDLK_s) menu_open();
    else if (key == SDLK_RETURN && n) {
        char p[384];
        sel_path(p, sizeof p);
        if (sel_dir()) go(p);
        else menu_open();   /* для файла — сразу меню: «Установить» у PKG первым */
    } else if (key == SDLK_ESCAPE) {
        if (!s_cwd[0]) return false;
        go_up();
    }
    return true;
}

/* ---------- рисование ---------- */

static void size_str(long long b, char *out, size_t n)
{
    if (b < 0) snprintf(out, n, "—");
    else if (b >= 1073741824LL) snprintf(out, n, "%.2f ГБ", (double)b / 1073741824.0);
    else if (b >= 1048576) snprintf(out, n, "%.1f МБ", (double)b / 1048576.0);
    else if (b >= 1024) snprintf(out, n, "%lld КБ", b >> 10);
    else snprintf(out, n, "%lld Б", b);
}

void files_draw(void)
{
    /* после выхода наверх — курсор на ту папку, откуда вышли */
    if (!s_busy && s_back[0]) {
        for (int i = 0; i < count(); i++)
            if (!strcmp(s_cwd[0] ? s_ent[i].name : vfs_basename(s_roots[i].path), s_back)) { s_sel = i; break; }
        s_back[0] = 0;
    }
    char sub[200] = "";
    if (s_cwd[0]) {
        char lab[96];
        vfs_store_label(s_cwd, lab, sizeof lab);
        const char *rel = vfs_is_net(s_cwd) ? strchr(s_cwd, '/') : s_cwd;
        snprintf(sub, sizeof sub, "%s · %s", lab, rel);
    }
    ui_header("Файлы", sub[0] ? sub : "Хранилища");
    int x = SIDEBAR_W + 40, y = HEADER_H + 8, w = g_app.W - x - 40;
    int list_h = g_app.H - FOOTER_H - y - 56, vis = list_h / ROW;
    int n = count();

    if (s_cwd[0]) {
        char fr[32];
        size_str(s_free, fr, sizeof fr);
        ui_textf(x + 8, y, COLOR_DIM, "%d · свободно %s%s%s", n, fr, s_clip[0] ? " · в буфере: " : "",
                 s_clip[0] ? vfs_basename(s_clip) : "");
    } else ui_text(x + 8, y, COLOR_DIM, "Сетевые хранилища добавляются в Настройках");
    y += 48;

    if (s_busy == 1 && !n) { ui_spinner(x + w / 2, y + 120, COLOR_ACCENT); }
    else if (!n) ui_text(x + 28, y + 20, s_err[0] ? COLOR_ERR : COLOR_DIM, s_err[0] ? s_err : "Папка пуста — □ меню: создать папку, вставить");

    if (s_sel < s_top) s_top = s_sel;
    if (s_sel >= s_top + vis) s_top = s_sel - vis + 1;
    for (int i = s_top; i < n && i < s_top + vis; i++) {
        SDL_Rect r = { x, y + (i - s_top) * ROW, w, ROW - 8 };
        bool sel = i == s_sel;
        ui_round(r, 14, sel ? COLOR_PANEL2 : COLOR_PANEL);
        if (sel) ui_round((SDL_Rect){ r.x, r.y + 14, 5, r.h - 28 }, 2, COLOR_ACCENT);
        if (!s_cwd[0]) {
            ui_text(r.x + 28, r.y + 10, COLOR_TEXT, s_roots[i].label);
            ui_text_right(r.x + r.w - 28, r.y + 10, COLOR_DIM, s_roots[i].net ? "сеть  ›" : "›");
            continue;
        }
        const VfsEnt *e = &s_ent[i];
        bool pkg = !e->dir && is_pkg(e->name);
        char sz[32];
        if (e->dir) snprintf(sz, sizeof sz, "папка  ›"); else size_str(e->size, sz, sizeof sz);
        int sw = 220;
        ui_clip_text(r.x + 28, r.y + 10, r.w - 56 - sw, e->dir ? COLOR_TEXT : pkg ? COLOR_ACCENT : COLOR_DIM, e->name);
        ui_text_right(r.x + r.w - 28, r.y + 10, COLOR_DIM, sz);
    }

    if (s_busy == 2) {   /* полоса операции */
        SDL_Rect b = { x, g_app.H - FOOTER_H - 52, w, 44 };
        ui_round(b, 14, COLOR_PANEL2);
        float f = s_total > 0 ? (float)s_done / (float)s_total : 0;
        ui_progress((SDL_Rect){ b.x + 16, b.y + 34, b.w - 32, 6 }, f, COLOR_ACCENT, COLOR_PANEL);
        char pr[64] = "";
        if (s_total > 100) { char a[24], t[24]; size_str(s_done, a, sizeof a); size_str(s_total, t, sizeof t); snprintf(pr, sizeof pr, "%s / %s", a, t); }
        else if (s_total == 100) snprintf(pr, sizeof pr, "%lld%%", (long long)s_done);
        ui_textf(b.x + 16, b.y + 4, COLOR_TEXT, "%s…  %s", s_op, pr);
    }

    if (s_menu_sel >= 0) {
        ui_fill_a((SDL_Rect){ 0, 0, g_app.W, g_app.H }, 0x000000, 160);
        int mw = 760, mh = 130 + s_menu_n * 70;
        SDL_Rect r = { (g_app.W - mw) / 2, (g_app.H - mh) / 2, mw, mh };
        ui_round(r, 22, COLOR_PANEL);
        char title[160];
        if (count()) { char p[384]; sel_path(p, sizeof p); snprintf(title, sizeof title, "%s", s_cwd[0] ? vfs_basename(p) : s_roots[s_sel].label); }
        else snprintf(title, sizeof title, "Эта папка");
        ui_clip_text(r.x + 40, r.y + 32, mw - 80, COLOR_TEXT, title);
        for (int i = 0; i < s_menu_n; i++) {
            SDL_Rect row = { r.x + 28, r.y + 100 + i * 70, mw - 56, 60 };
            bool on = i == s_menu_sel;
            bool confirm = s_menu[i] == A_DELETE && s_del_until && (int32_t)(s_del_until - SDL_GetTicks()) > 0;
            if (on) ui_round(row, 16, confirm ? COLOR_ERR : COLOR_ACCENT);
            ui_text(row.x + 24, row.y + 13, on ? 0xffffff : s_menu[i] == A_DELETE ? COLOR_ERR : COLOR_TEXT,
                    confirm ? "Точно удалить? ✕ ещё раз" : A_NAME[s_menu[i]]);
        }
        ui_footer("✕ выбрать     ○ закрыть");
        return;
    }
    if (s_busy == 2) ui_footer(s_menu_sel < 0 ? "○ остановить" : "");
    else if (!s_cwd[0]) ui_footer("✕ открыть     □ меню     △ обновить     L1 / R1 разделы");
    else ui_footer("✕ открыть     □ меню     △ обновить     ○ назад");
}
