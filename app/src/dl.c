#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdarg.h>
#include <unistd.h>

#include <SDL.h>

#include "dl.h"
#include "app.h"
#include "bt/bt.h"
#include "net/http.h"
#include "net/net.h"
#include "net/rpi.h"
#include "install/install.h"
#include "sys/fw.h"
#include "sys/fs.h"
#include "sys/log.h"
#include "sys/job.h"
#include "sys/config.h"
#include "sys/vfs.h"
#include "sys/goldhen.h"

#define MAX_DL 16

#define PLAN_MAX 64   /* PKG к установке: игра, патч и все DLC (бывает за 40) */

struct Download {
    char  url[1200];
    char  title[256];
    char  cover[400];
    char  status[512];
    char  plan_reason[128];
    char  voice[32];    /* выбранная озвучка, "" — оригинальная */
    BtTorrent *bt;
    DlState state;
    int   install_pct;
    int   plan[PLAN_MAX];
    int   plan_n;
    int   plan_all;     /* исходный размер плана — для удаления файлов, включая недокачанные */
    volatile bool stop;
    SDL_Thread *thread;
    SDL_mutex *lock;
    bool  downloaded;   /* торрент докачан, осталась установка */
    bool  resumed;      /* на диске уже есть часть файлов — место считаем после проверки */
    char  dir[192];     /* куда качаем: память консоли, /mnt/usbN/... или netN:/... */
    int   installed_n;  /* сколько файлов плана уже установлено */
    bool  install_ok;   /* «только скачать»: пользователь нажал ✕ на скачанном */
    bool  slot;         /* занимает место в очереди одновременных загрузок */
    volatile bool seed_stop;   /* ✕ на раздаче */
    int   sel[256];     /* файлы, выбранные вручную (индексы торрента); sel_n == 0 — подбор автоматически */
    int   sel_n;
    bool  flat;         /* dir — своя папка игры, файлы раздачи прямо в ней (с 2.0); старые — dir/<имя раздачи> */
    bool  reapply;      /* поставлена на паузу ради нового выбора файлов — после остановки продолжить */
    int   next_sel[256], next_sel_n;
    int   auto_plan[PLAN_MAX], auto_n;   /* что подобрал inst_plan — порядок установки для выбранных вручную */
};


void dl_clean_title(const char *t, char *name, size_t nsz, char *ver, size_t vsz)
{
    if (!t) t = "";
    while (*t == ' ') t++;
    if (!strncmp(t, "[PS4]", 5)) t += 5;
    while (*t == ' ') t++;
    snprintf(name, nsz, "%s", t);
    if (ver) *ver = 0;
    const char *lb = strrchr(t, '[');
    if (ver && lb && strchr(lb, ']')) snprintf(ver, vsz, "%.*s", (int)(strchr(lb, ']') - lb - 1), lb + 1);
    char *cut = strstr(name, " (CUSA");
    if (!cut) cut = strchr(name, '(');
    if (!cut) cut = strrchr(name, '[');
    if (cut) *cut = 0;
    for (size_t n = strlen(name); n && name[n - 1] == ' '; n--) name[n - 1] = 0;
}

/* Папка игры внутри выбранной: «Игры/Subnautica». Без символов, которые не любят FAT/NTFS/SMB. */
static void game_dir(const char *base, const char *title, char *out, size_t sz)
{
    char name[128];
    dl_clean_title(title, name, sizeof name, NULL, 0);
    for (char *c = name; *c; c++) if (strchr("/\\:*?\"<>|", *c) || (unsigned char)*c < 32) *c = '_';
    for (size_t n = strlen(name); n && (name[n - 1] == ' ' || name[n - 1] == '.'); n--) name[n - 1] = 0;
    snprintf(out, sz, "%s/%s", base, name[0] ? name : "Игра");
}

static Download *s_items[MAX_DL];
static int s_count;
static SDL_atomic_t s_busy;   /* сколько загрузок сейчас качается */
static SDL_SpinLock s_list_init;
static SDL_mutex *s_list_lock;

static void list_lock(void)
{
    SDL_AtomicLock(&s_list_init);
    if (!s_list_lock) s_list_lock = SDL_CreateMutex();
    SDL_AtomicUnlock(&s_list_init);
    SDL_LockMutex(s_list_lock);
}
static void list_unlock(void) { SDL_UnlockMutex(s_list_lock); }

static void drop_slot(Download *d) { if (d->slot) { d->slot = false; SDL_AtomicAdd(&s_busy, -1); } }

/* Ждёт своей очереди: одновременно качается не больше g_cfg.dl_max. false — нажали паузу. */
static bool take_slot(Download *d)
{
    if (d->slot) return true;
    for (;;) {
        int v = SDL_AtomicGet(&s_busy);
        if (v < (g_cfg.dl_max > 0 ? g_cfg.dl_max : 1) && SDL_AtomicCAS(&s_busy, v, v + 1)) { d->slot = true; return true; }
        if (d->stop) return false;
        SDL_LockMutex(d->lock);
        d->state = DL_TRACKER;
        snprintf(d->status, sizeof d->status, "В очереди · одновременно качается не больше %d", g_cfg.dl_max);
        SDL_UnlockMutex(d->lock);
        sleep(1);
    }
}

/* Раздавать после загрузки: включено в настройках и отдача не запрещена. */
static bool seed_wanted(const Download *d) { (void)d; return g_cfg.seed_ratio != 0 && g_cfg.bt_up >= 0; }

static void set_state(Download *d, DlState s, const char *fmt, ...)
{
    if (s != DL_TRACKER && s != DL_DOWNLOAD) drop_slot(d);   /* скачивание кончилось — место в очереди свободно */
    SDL_LockMutex(d->lock);
    bool changed = d->state != s;
    d->state = s;
    if (fmt) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(d->status, sizeof d->status, fmt, ap);
        va_end(ap);
    }
    SDL_UnlockMutex(d->lock);
    if (changed) log_printf("dl '%s': state %d: %s", d->title, (int)s, d->status);
}

#define MARGIN (512LL << 20)   /* запас на внутренней памяти сверх расчёта */

/* Качаем не во внутреннюю память (USB или сетевое хранилище) — там своё свободное место. */
static bool on_ext(const Download *d) { return !strncmp(d->dir, "/mnt/usb", 8) || vfs_is_net(d->dir); }

static long long plan_bytes(const Download *d, int from)
{
    long long b = 0;
    for (int i = from; d->bt && i < d->plan_n; i++) b += (long long)bt_file_size(d->bt, d->plan[i]);
    return b;
}

/* Сколько места ещё займёт загрузка: докачка там, где лежат файлы, и копия при установке —
   всегда во внутренней памяти. ext=true — считаем для внешнего хранилища. */
static long long need_bytes(const Download *d, bool ext)
{
    if (!d->bt || d->state == DL_DONE || d->state == DL_ERROR) return 0;
    long long left_dl = d->downloaded ? 0 : (long long)(bt_total_bytes(d->bt) - bt_done_bytes(d->bt));
    long long inst = plan_bytes(d, d->installed_n);
    if (ext) return on_ext(d) ? left_dl : 0;
    return (on_ext(d) ? 0 : left_dl) + inst;
}

/* Одно хранилище: /mnt/usbN или netN: — папки игр внутри разные, место общее. */
static bool same_store(const char *a, const char *b)
{
    size_t n = vfs_is_net(a) ? 5 : !strncmp(a, "/mnt/usb", 8) ? 9 : 5;   /* "net0:", "/mnt/usb0", "/data" */
    return !strncmp(a, b, n);
}

/* Сумма «обещанного» другими загрузками: так две загрузки не займут одно и то же место. */
static long long reserved(bool ext, const Download *except)
{
    long long r = 0;
    list_lock();
    for (int i = 0; i < s_count; i++)
        if (s_items[i] != except && (!ext || same_store(s_items[i]->dir, except->dir)))
            r += need_bytes(s_items[i], ext);
    list_unlock();
    return r;
}

static void fmt_gb(long long b, char *out, size_t n) { snprintf(out, n, "%.1f ГБ", (double)b / 1e9); }

/* USB: подключён ли диск и влезут ли PKG больше 4 ГБ (FAT32 их не держит). false — статус выставлен. */
static bool check_usb(Download *d)
{
    if (strncmp(d->dir, "/mnt/usb", 8) || !d->bt) return true;
    FsUsb u[8];
    int n = fs_usb_list(u, 8);
    if (n == 0) {   /* ноль дисков или нет окна GoldHEN — во втором случае не гадаем */
        if (!gh_enter()) return true;
        gh_leave();
    }
    for (int i = 0; i < n; i++) {
        size_t pl = strlen(u[i].path);
        if (strncmp(d->dir, u[i].path, pl) || (d->dir[pl] && d->dir[pl] != '/')) continue;
        if (strcmp(u[i].fstype, "msdosfs")) return true;
        for (int k = 0; k < d->plan_n; k++)
            if (bt_file_size(d->bt, d->plan[k]) >= 0xFFFFFFFFull) {
                set_state(d, DL_ERROR, "USB-диск в FAT32 — PKG больше 4 ГБ на него не записать. Отформатируйте диск в exFAT (Настройки → USB) или качайте в память консоли");
                return false;
            }
        return true;
    }
    set_state(d, DL_ERROR, "USB-диск не подключён — вставьте его или смените папку: Настройки → Куда качать");
    return false;
}

/* false — места не хватит, статус уже выставлен. */
static bool check_space(Download *d)
{
    if (!check_usb(d)) return false;
    long long need = need_bytes(d, false), fr = fs_free_bytes(HUB_ROOT);
    if (fr >= 0 && need + MARGIN > fr - reserved(false, d)) {
        char a[32], b[32];
        fmt_gb(need, a, sizeof a); fmt_gb(fr - reserved(false, d), b, sizeof b);
        set_state(d, DL_ERROR, "Не хватит памяти консоли: нужно %s, свободно %s", a, b);
        return false;
    }
    if (on_ext(d)) {
        need = need_bytes(d, true);
        fr = vfs_free(d->dir);
        if (fr >= 0 && need > fr - reserved(true, d)) {
            char a[32], b[32];
            fmt_gb(need, a, sizeof a); fmt_gb(fr - reserved(true, d), b, sizeof b);
            set_state(d, DL_ERROR, "Не хватит места на %s: нужно %s, свободно %s",
                      vfs_is_net(d->dir) ? "сетевом хранилище" : "USB", a, b);
            return false;
        }
    }
    return true;
}

/* Удаляет скачанные файлы плана и опустевшие каталоги раздачи. */
static void delete_file(Download *d, int idx)
{
    char full[1400];
    bt_file_full(d->bt, idx, full, sizeof full);
    if (vfs_remove_one(full)) log_printf("deleted %s", full);
    /* подкаталоги внутри раздачи, если опустели */
    for (char *sl = strrchr(full, '/'); sl && sl > full + strlen(bt_dir(d->bt)); sl = strrchr(full, '/')) {
        *sl = 0;
        vfs_remove_one(full);
    }
}

static void delete_files(Download *d)
{
    if (!d->bt) return;
    for (int i = 0; i < (d->sel_n ? d->sel_n : d->plan_all); i++) delete_file(d, d->sel_n ? d->sel[i] : d->plan[i]);
    char st[1400];
    snprintf(st, sizeof st, "%s/.ps4hub-state", bt_dir(d->bt));   /* сохранённый прогресс торрента (STATE_NAME в bt.c) */
    vfs_remove_one(st);
    vfs_remove_one(bt_dir(d->bt));
}

static void progress_cb(void *ud, int pct)
{
    Download *d = ud;
    int idle = rpi_idle_sec();
    SDL_LockMutex(d->lock);
    d->install_pct = pct;
    /* установщик PS4 забирает пакет у приложения: закроют его — установка оборвётся, на игре останется замок */
    if (idle >= 60)
        snprintf(d->status, sizeof d->status, "Установка %d из %d · пауза PS4 %d мин — это нормально, не закрывайте приложение",
                 d->installed_n + 1, d->plan_n, idle / 60);
    else
        snprintf(d->status, sizeof d->status, "Установка %d из %d · не закрывайте приложение", d->installed_n + 1, d->plan_n);
    SDL_UnlockMutex(d->lock);
}

static bool is_pkg(const char *p) { size_t n = strlen(p); return n > 4 && !strcasecmp(p + n - 4, ".pkg"); }

/* Выбор файлов вручную (d->sel): качаем их, ставим выбранные PKG — сначала в порядке автоподбора, потом остальные. */
static void apply_sel(Download *d)
{
    BtTorrent *bt = d->bt;
    int n = 0;
    for (int a = 0; a < d->auto_n; a++)
        for (int i = 0; i < d->sel_n; i++) if (d->sel[i] == d->auto_plan[a]) { d->plan[n++] = d->auto_plan[a]; break; }
    for (int i = 0; i < d->sel_n && n < PLAN_MAX; i++) {
        bool in = false;
        for (int k = 0; k < n; k++) in |= d->plan[k] == d->sel[i];
        if (!in && is_pkg(bt_file_path(bt, d->sel[i]))) d->plan[n++] = d->sel[i];
    }
    d->plan_n = d->plan_all = n;
    snprintf(d->plan_reason, sizeof d->plan_reason, "файлы выбраны вручную");
    bt_select(bt, d->sel, d->sel_n);
    log_printf("dl: выбрано вручную %d файлов, к установке %d", d->sel_n, n);
}

/* Ставит недоставленные PKG плана. false — ошибка, статус уже выставлен. */
static bool install_all_locked(Download *d)
{
    BtTorrent *bt = d->bt;
    set_state(d, DL_INSTALL, "Установка…");
    for (int i = d->installed_n; i < d->plan_n; i++) {
        char full[1400];
        bt_file_full(bt, d->plan[i], full, sizeof full);
        set_state(d, DL_INSTALL, "Установка %d из %d…", i + 1, d->plan_n);
        d->install_pct = 0;
        int rc = inst_install(full, progress_cb, d);
        if ((rc == -2 || rc == -3) && i > 0) {   /* патч/DLC не под эту прошивку или к другой игре (регион) — игра уже стоит, пропускаем */
            log_printf("skip %s: rc %d", bt_file_path(bt, d->plan[i]), rc);
            d->installed_n = i + 1;
            continue;
        }
        if (rc == -18) { set_state(d, DL_PAUSED, "Установка отменена · ✕ — поставить заново"); return false; }
        if (rc != 0) {
            set_state(d, DL_ERROR, "%s · ✕ — повторить", inst_strerror(rc));
            log_printf("install fail %d: %s", rc, bt_file_path(bt, d->plan[i]));
            return false;
        }
        d->installed_n = i + 1;
    }
    d->installed_n = d->plan_n;
    return true;
}

/* PS4 ставит пакеты по одному: две установки сразу путают её очередь (задачи виснут в
   Уведомления → Загрузки), поэтому остальные игры ждут здесь. ✕ на ожидающей — пауза. */
static SDL_atomic_t s_installing;

static bool install_all(Download *d)
{
    while (!SDL_AtomicCAS(&s_installing, 0, 1)) {
        if (d->stop) { set_state(d, DL_PAUSED, "Пауза — X, чтобы продолжить"); return false; }
        set_state(d, DL_TRACKER, "Скачано · ждёт, пока поставится другая игра");
        sleep(1);
    }
    bool ok = install_all_locked(d);
    SDL_AtomicSet(&s_installing, 0);
    return ok;
}

/* Раздаём после загрузки, пока не наберём рейтинг или время (Настройки → Торрент-клиент), или пока не нажмут ✕. */
static void seed(Download *d)
{
    BtTorrent *bt = d->bt;
    d->seed_stop = false;
    uint32_t t0 = SDL_GetTicks();
    double total = (double)bt_total_bytes(bt);
    while (!d->stop && !d->seed_stop && bt_state(bt) == BT_SEED) {
        double ratio = total > 0 ? (double)bt_up_bytes(bt) / total : 0;
        uint32_t min = (SDL_GetTicks() - t0) / 60000;
        if (g_cfg.seed_ratio == 0 || (g_cfg.seed_ratio > 0 && ratio * 10 >= g_cfg.seed_ratio)) break;
        if (g_cfg.seed_min > 0 && min >= (uint32_t)g_cfg.seed_min) break;
        char lim[48] = "";
        if (g_cfg.seed_min > 0) snprintf(lim, sizeof lim, " · ещё %u мин", g_cfg.seed_min - min);
        set_state(d, DL_SEED, "Раздаём · отдано %llu МБ, рейтинг %.2f · %.1f МБ/с · пиров: %d%s · ✕ — хватит",
                  (unsigned long long)(bt_up_bytes(bt) >> 20), ratio, bt_up_speed(bt) / 1048576.0, bt_peers(bt), lim);
        usleep(500000);
    }
    log_printf("dl: раздача окончена, отдано %llu МБ", (unsigned long long)(bt_up_bytes(bt) >> 20));
}

static int dl_thread(void *ud)
{
    Download *d = ud;

    if (!d->bt) {
        set_state(d, DL_FETCH, "Получаем торрент…");
        char *body = NULL;
        size_t len = 0;
        int st = 0;
        for (int tryn = 0; tryn < 5 && (tryn == 0 || !d->stop); tryn++) {   /* сразу после запуска сеть бывает ещё не готова */
            if (tryn) sleep(3);
            free(body); body = NULL;
            st = http_get_mem(d->url, &body, &len, 4u * 1024 * 1024);
            if (st == 200 && body) break;
        }
        if (st != 200 || !body) {
            char why[256];
            if (st > 0) snprintf(why, sizeof why, "сайт ответил ошибкой %d — попробуйте позже", st);
            else net_why(d->url, why, sizeof why);
            set_state(d, DL_ERROR, "Торрент не скачался: %s", why);
            free(body);
            return 0;
        }
        if (vfs_is_net(d->dir)) vfs_mkdir(d->dir, NULL, 0); else fs_mkdir_p(d->dir);
        BtTorrent *bt = bt_parse(body, len, d->dir, d->flat);
        free(body);
        if (!bt) { set_state(d, DL_ERROR, "Битый торрент-файл"); return 0; }

        int n = bt_file_count(bt);   /* бывает за тысячу (Driveclub: игра — 1047-й файл после DLC) */
        const char **files = malloc(sizeof *files * (size_t)(n ? n : 1));
        uint64_t *sizes = malloc(sizeof *sizes * (size_t)(n ? n : 1));
        if (!files || !sizes) { free(files); free(sizes); bt_free(bt); set_state(d, DL_ERROR, "Нет памяти"); return 0; }
        for (int i = 0; i < n; i++) { files[i] = bt_file_path(bt, i); sizes[i] = bt_file_size(bt, i); }
        d->plan_n = inst_plan(files, sizes, n, fw_major() * 100 + fw_minor(), d->voice, d->title, d->plan, PLAN_MAX,
                              d->plan_reason, sizeof d->plan_reason);
        free(files);
        free(sizes);
        memcpy(d->auto_plan, d->plan, sizeof d->plan);
        d->auto_n = d->plan_n;
        d->bt = bt;
        if (d->sel_n) apply_sel(d);   /* выбор, сохранённый до перезапуска */
        else {
            if (d->plan_n == 0) { d->bt = NULL; set_state(d, DL_ERROR, "%s", d->plan_reason); bt_free(bt); return 0; }
            for (int i = 0; i < d->plan_n; i++) log_printf("dl plan: %s", bt_file_path(bt, d->plan[i]));
            bt_select(bt, d->plan, d->plan_n);   /* лишние версии из раздачи не качаем */
            d->plan_all = d->plan_n;
        }
    }
    BtTorrent *bt = d->bt;
    if (!d->resumed && !check_space(d)) return 0;
    bool space_ok = !d->resumed;

    if (d->stop) { set_state(d, DL_PAUSED, "Пауза — X, чтобы продолжить"); return 0; }   /* восстановлена на паузе */
    if (!d->downloaded) {
        if (!take_slot(d)) { set_state(d, DL_PAUSED, "Пауза — X, чтобы продолжить"); return 0; }
        set_state(d, DL_TRACKER, "Подключаемся к раздаче…");
        bt_seed(bt, seed_wanted(d));
        bt_start(bt);
        while (!d->stop) {
            BtState bs = bt_state(bt);
            if (bs == BT_DONE || bs == BT_SEED) break;
            if (bs == BT_ERROR) {
                bt_stop(bt);
                /* игра скачана целиком, а не хватает только патча/DLC — ставим то, что есть */
                /* ошибка записи — не «неполная раздача»: ставить недописанное нельзя */
                if (!strncmp(bt_error(bt), "Ошибка записи", strlen("Ошибка записи"))) { set_state(d, DL_ERROR, "%s · ✕ — повторить", bt_error(bt)); return 0; }
                int keep = 0;
                while (keep < d->plan_n && bt_file_complete(bt, d->plan[keep])) keep++;
                if (keep == 0) {
                    /* раздающих сейчас нет в сети — это не ошибка: ждём и пробуем снова */
                    log_printf("dl: нет раздающих (%s), повтор через 5 мин", bt_error(bt));
                    for (int sec = 300; sec > 0 && !d->stop; sec--) {
                        set_state(d, DL_TRACKER, "Сейчас никто не раздаёт · %llu / %llu МБ · повторим через %d:%02d",
                                  (unsigned long long)(bt_done_bytes(bt) >> 20), (unsigned long long)(bt_total_bytes(bt) >> 20),
                                  sec / 60, sec % 60);
                        sleep(1);
                    }
                    if (!d->stop) { set_state(d, DL_TRACKER, "Ищем раздающих…"); bt_start(bt); }
                    continue;
                }
                for (int i = keep; i < d->plan_n; i++) log_printf("dl: не докачан %s", bt_file_path(bt, d->plan[i]));
                snprintf(d->plan_reason, sizeof d->plan_reason, "в раздаче нет %d из %d файлов — ставим скачанное",
                         d->plan_n - keep, d->plan_n);
                d->plan_n = keep;
                break;
            }
            if (bs == BT_DOWNLOAD && !space_ok) {   /* после проверки известно, сколько осталось докачать */
                space_ok = true;
                if (!check_space(d)) { bt_stop(bt); return 0; }
            }
            if (bs == BT_CHECK) set_state(d, DL_TRACKER, "Проверяем скачанное…");
            else if (bs == BT_DOWNLOAD)
                set_state(d, DL_DOWNLOAD, "%llu / %llu МБ · пиров: %d · %s",
                          (unsigned long long)(bt_done_bytes(bt) >> 20),
                          (unsigned long long)(bt_total_bytes(bt) >> 20), bt_peers(bt), d->plan_reason);
            usleep(300000);
        }
        log_printf("dl: торрент закончен (%d)", (int)bt_state(bt));
        if (d->stop || bt_state(bt) != BT_SEED) bt_stop(bt);   /* раздача идёт дальше, пока ставим */
        if (d->stop) { set_state(d, DL_PAUSED, "Пауза — X, чтобы продолжить"); return 0; }
        d->downloaded = true;
        if (!space_ok && !check_space(d)) { bt_stop(bt); return 0; }   /* всё уже было скачано — проверяем место под установку */
    }

    bool installed = d->installed_n >= d->plan_n;
    if (!installed && (!g_cfg.manual_inst || d->install_ok)) {
        if (!install_all(d)) { bt_stop(bt); return 0; }
        installed = true;
    }
    if (bt_state(bt) == BT_SEED) seed(d);
    bt_stop(bt);
    if (d->stop) { set_state(d, DL_PAUSED, "Пауза — X, чтобы продолжить"); return 0; }
    if (d->plan_n == 0) { set_state(d, DL_DONE, "Скачано · PKG не выбраны, ставить нечего"); return 0; }
    if (!installed) { set_state(d, DL_PAUSED, "Скачано · ✕ — установить"); return 0; }
    if (!g_cfg.keep_pkg) delete_files(d);   /* PKG больше не нужен — освобождаем место */
    if (d->plan_n < d->plan_all)
        set_state(d, DL_DONE, "Игра установлена, но патча/DLC в раздаче нет (сида нет)");
    else
        set_state(d, DL_DONE, g_cfg.keep_pkg ? "Установлено" : "Установлено, скачанные файлы удалены");
    return 0;
}

#define DL_LIST HUB_ROOT "/downloads.txt"

/* Незавершённые загрузки переживают перезапуск: paused\tdir\turl\ttitle\tcover\tvoice\tустановлено\tвыбор на строку
   (выбор — индексы файлов через запятую). 
   Вызывается только из главного потока. */
static void save_list(void)
{
    size_t cap = MAX_DL * 4096;
    char *buf = malloc(cap);
    if (!buf) return;
    size_t n = 0;
    for (int i = 0; i < s_count; i++) {
        Download *d = s_items[i];
        if (d->state == DL_DONE) continue;
        char sel[1200] = "";
        size_t sl = 0;
        for (int k = 0; k < d->sel_n && sl + 12 < sizeof sel; k++) {
            int w = snprintf(sel + sl, sizeof sel - sl, k ? ",%d" : "%d", d->sel[k]);
            if (w < 0 || (size_t)w >= sizeof sel - sl) break;
            sl += (size_t)w;
        }
        int w = snprintf(buf + n, cap - n, "%d\t%s\t%s\t%s\t%s\t%s\t%d\t%s\t%d\n", d->state == DL_PAUSED,
                         d->dir, d->url, d->title, d->cover, d->voice, d->installed_n, sel, d->flat);
        if (w < 0) break;
        if ((size_t)w >= cap - n) { n = cap - 1; break; }
        n += (size_t)w;
    }
    fs_write_file(DL_LIST, buf, n);
    free(buf);
}

static Download *new_dl(const char *url, const char *title, const char *cover, const char *voice, const char *dir, bool paused, bool restored,
                        int installed, const char *sel, bool flat)
{
    if (s_count >= MAX_DL) return NULL;
    Download *d = calloc(1, sizeof *d);
    if (!d) return NULL;
    snprintf(d->url, sizeof d->url, "%s", url);
    snprintf(d->title, sizeof d->title, "%s", title);
    snprintf(d->cover, sizeof d->cover, "%s", cover ? cover : "");
    snprintf(d->dir, sizeof d->dir, "%s", dir);
    snprintf(d->voice, sizeof d->voice, "%s", voice ? voice : "");
    d->lock = SDL_CreateMutex();
    d->state = DL_FETCH;
    snprintf(d->status, sizeof d->status, "В очереди");
    d->stop = paused;   /* поток получит торрент (нужен для удаления файлов) и сразу встанет на паузу */
    d->resumed = restored;
    d->installed_n = installed;
    d->flat = flat;
    for (const char *p = sel; p && *p && d->sel_n < 256; p = strchr(p, ',') ? strchr(p, ',') + 1 : "")
        d->sel[d->sel_n++] = atoi(p);
    list_lock();
    if (s_count >= MAX_DL) {
        list_unlock();
        SDL_DestroyMutex(d->lock);
        free(d);
        return NULL;
    }
    s_items[s_count++] = d;
    list_unlock();
    d->thread = thread_big(dl_thread, "dl", d);
    return d;
}

Download *dl_add(const char *torrent_url, const char *title, const char *cover_url, const char *voice)
{
    char base[192], dir[192];
    cfg_dl_dir(base, sizeof base);
    game_dir(base, title, dir, sizeof dir);
    Download *d = new_dl(torrent_url, title, cover_url, voice, dir, false, false, 0, "", true);
    if (d) save_list();
    return d;
}

void dl_restore(void)
{
    size_t len = 0;
    char *buf = fs_read_file(DL_LIST, &len);
    if (!buf) return;
    for (char *line = buf, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        char *f[9] = { line };
        int k = 1;
        for (char *p = line; *p && k < 9; p++) if (*p == '\t') { *p = 0; f[k++] = p + 1; }
        if (k < 5 || !f[2][0]) continue;   /* битая строка */
        if (new_dl(f[2], f[3], f[4], k > 5 ? f[5] : "", f[1], f[0][0] == '1', true, k > 6 ? atoi(f[6]) : 0, k > 7 ? f[7] : "", k > 8 && f[8][0] == '1'))
            log_printf("dl restore: %s", f[3]);
    }
    free(buf);
}

/* Новый выбор файлов (next_sel) вступает в силу. Только при остановленном потоке. */
static void set_sel(Download *d)
{
    for (int i = 0; i < (d->sel_n ? d->sel_n : d->plan_all); i++) {   /* снятые файлы с диска убираем */
        int f = d->sel_n ? d->sel[i] : d->plan[i];
        bool keep = false;
        for (int k = 0; k < d->next_sel_n; k++) keep |= d->next_sel[k] == f;
        if (!keep) delete_file(d, f);
    }
    memcpy(d->sel, d->next_sel, sizeof d->sel);
    d->sel_n = d->next_sel_n;
    apply_sel(d);
    d->downloaded = false;
    d->installed_n = 0;
    d->resumed = true;
}

int dl_file_count(Download *d) { int n = d->bt ? bt_file_count(d->bt) : 0; return n > 256 ? 256 : n; }
const char *dl_file_path(Download *d, int i) { return bt_file_path(d->bt, i); }
double dl_file_size(Download *d, int i) { return (double)bt_file_size(d->bt, i); }

void dl_files_get(Download *d, bool *on)
{
    int n = dl_file_count(d);
    memset(on, 0, (size_t)n);
    for (int i = 0; i < (d->sel_n ? d->sel_n : d->plan_all); i++) {
        int f = d->sel_n ? d->sel[i] : d->plan[i];
        if (f >= 0 && f < n) on[f] = true;
    }
}

bool dl_files_set(Download *d, const bool *on)
{
    DlState st = d->state;
    if (!d->bt) { app_error("Торрент ещё не получен — подождите"); return false; }
    if (st == DL_INSTALL || st == DL_SEED || st == DL_DONE) { app_error("Сейчас файлы не поменять: идёт установка или раздача"); return false; }
    int n = 0;
    for (int i = 0; i < dl_file_count(d); i++) if (on[i]) d->next_sel[n++] = i;
    if (!n) { app_error("Выберите хотя бы один файл"); return false; }
    d->next_sel_n = n;
    if (d->thread && st != DL_TRACKER && st != DL_DOWNLOAD) { app_error("Подождите секунду"); return false; }
    if (d->thread) {   /* качается: встаём, а dl_poll применит выбор и продолжит */
        d->reapply = true;
        d->stop = true;
        set_state(d, DL_TRACKER, "Меняем выбор файлов…");
        return true;
    }
    set_sel(d);
    save_list();
    return true;
}

void dl_poll(void)
{
    for (int i = 0; i < s_count; i++) {
        Download *d = s_items[i];
        DlState st = d->state;
        if (d->thread && (st == DL_DONE || st == DL_ERROR || st == DL_PAUSED)) {
            SDL_WaitThread(d->thread, NULL);
            d->thread = NULL;
            if (d->reapply) { d->reapply = false; set_sel(d); dl_pause(d); }   /* встала ради нового выбора — продолжаем */
            save_list();   /* готовые выпадают из списка, пауза запоминается */
        }
    }
}

int dl_count(void) { return s_count; }
Download *dl_get(int i) { return (i >= 0 && i < s_count) ? s_items[i] : NULL; }

DlState dl_state(Download *d) { return d->state; }
float dl_progress(Download *d) { return d->bt ? bt_progress(d->bt) : 0; }
double dl_speed(Download *d) { return d->bt && d->state != DL_SEED ? bt_speed(d->bt) : 0; }
double dl_total(Download *d) { return d->bt ? (double)bt_total_bytes(d->bt) : 0; }
const char *dl_title(Download *d) { return d->title; }
const char *dl_cover(Download *d) { return d->cover; }
const char *dl_status(Download *d)
{
    static char snap[256];
    SDL_LockMutex(d->lock);
    snprintf(snap, sizeof snap, "%s", d->status);
    SDL_UnlockMutex(d->lock);
    return snap;
}
int dl_pct_install(Download *d) { return d->install_pct; }

/* X на загрузке: идёт — пауза; пауза или ошибка — продолжить (с докачкой). */
void dl_pause(Download *d)
{
    if (!d) return;
    if (d->state == DL_SEED) { d->seed_stop = true; return; }
    if (d->state == DL_INSTALL) {   /* отмена — только вторым нажатием, случайно не оборвать */
        static Download *s_cd;
        static uint32_t s_cu;
        if (s_cd != d || SDL_GetTicks() > s_cu) {
            s_cd = d;
            s_cu = SDL_GetTicks() + 6000;
            app_status("Нажмите ✕ ещё раз, чтобы отменить установку");
            return;
        }
        s_cu = 0;
        rpi_cancel();
        return;
    }
    if (d->state == DL_DOWNLOAD || d->state == DL_TRACKER) {
        d->stop = true;
        return;
    }
    if ((d->state == DL_PAUSED || d->state == DL_ERROR) && !d->thread) {
        d->stop = false;
        d->resumed = true;
        d->install_ok = d->downloaded;   /* ✕ на скачанном — это «установить» */
        set_state(d, DL_TRACKER, "Продолжаем…");
        d->thread = thread_big(dl_thread, "dl", d);
        save_list();
    }
}

/* Остановка торрента ждёт, пока закроются соединения с пирами (на раздаче — секунд 8), поэтому в фоне. */
static int remove_worker(void *ud)
{
    Download *d = ud;
    if (d->thread) SDL_WaitThread(d->thread, NULL);   /* поток сам гасит торрент */
    drop_slot(d);
    if (d->bt) { bt_stop(d->bt); delete_files(d); bt_free(d->bt); }   /* удалить загрузку = удалить её файлы */
    /* торрент не скачался или план сменился — файлы остались бы невидимыми; у новых загрузок папка своя */
    bool shared = false;
    list_lock();
    for (int i = 0; i < s_count; i++) shared |= !strcmp(s_items[i]->dir, d->dir);
    list_unlock();
    char err[128];
    if (d->flat && !shared && vfs_is_dir(d->dir) && vfs_remove(d->dir, err, sizeof err)) log_printf("deleted %s", d->dir);
    SDL_DestroyMutex(d->lock);
    free(d);
    return 0;
}

void dl_remove(int i)
{
    list_lock();
    if (i < 0 || i >= s_count) { list_unlock(); return; }
    Download *d = s_items[i];
    if (d->state == DL_INSTALL) { list_unlock(); app_error("Идёт установка — дождитесь конца"); return; }
    d->stop = true;
    memmove(s_items + i, s_items + i + 1, sizeof(Download *) * (size_t)(s_count - i - 1));
    s_count--;
    list_unlock();
    save_list();
    SDL_Thread *t = thread_big(remove_worker, "dl_rm", d);
    if (t) SDL_DetachThread(t);
    else remove_worker(d);   /* поток не создался — по-старому, с задержкой */
}
