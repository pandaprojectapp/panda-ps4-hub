#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <wchar.h>
#include <orbis/ImeDialog.h>
#include <string.h>
#include <stdarg.h>
#include <time.h>

#include <SDL.h>
#include <orbis/libkernel.h>
#include <orbis/SystemService.h>
#include <orbis/Sysmodule.h>

#include "app.h"
#include "screens.h"
#include "ui/ui.h"
#include "net/net.h"
#include "sys/log.h"
#include "sys/fs.h"
#include "sys/config.h"
#include "sys/wishlist.h"
#include "sys/update.h"
#include "catalog/genres.h"
#include "files.h"
#include "sys/fw.h"
#include "sys/crash.h"
#include "net/server.h"
#include "dl.h"
#include "install/install.h"

App g_app;

void app_status(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_app.status, sizeof g_app.status, fmt, ap);
    va_end(ap);
    g_app.status_until = SDL_GetTicks() + 4000;
    g_app.status_is_error = false;
}

void app_error(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_app.status, sizeof g_app.status, fmt, ap);
    va_end(ap);
    g_app.status_until = SDL_GetTicks() + 10000;   /* в ошибке совет, что делать, — его надо успеть прочитать */
    g_app.status_is_error = true;
}

static SDL_Joystick *pad;

static bool btn(int b)
{
    static uint32_t prev;
    if (!pad) return false;
    uint8_t now = SDL_JoystickGetButton(pad, b);
    uint8_t was = (prev >> b) & 1;
    if (now && !was) log_printf("pad button %d", b);
    if (now) prev |= 1u << b;
    else prev &= ~(1u << b);
    return now && !was;
}

static const int DIR_KEYS[4] = { SDLK_UP, SDLK_DOWN, SDLK_LEFT, SDLK_RIGHT };

static int hat_dir(void)
{
    if (!pad) return -1;
    int h = SDL_JoystickGetHat(pad, 0);
    if (h & SDL_HAT_UP) return 0;
    if (h & SDL_HAT_DOWN) return 1;
    if (h & SDL_HAT_LEFT) return 2;
    if (h & SDL_HAT_RIGHT) return 3;
    return -1;
}

static void refresh_free(void)
{
    g_app.free_bytes = fs_free_bytes(HUB_ROOT);
}

static void open_screen(Screen s)
{
    if (g_app.job) return;
    g_app.screen = s;
    if (s != SCREEN_ITEM) { g_app.sel = 0; g_app.scroll = 0; }
    if (s == SCREEN_CATALOG && !g_app.cat) screens_start_catalog(1);
    if (s == SCREEN_SETTINGS) { refresh_free(); screens_settings_refresh(); }
    if (s == SCREEN_LIBRARY) screens_start_library();
    if (s == SCREEN_FILES) files_open();
    if (s == SCREEN_SEARCH && !g_app.search) g_app.sel = 0;
}

/* Разделы бокового меню по кругу; карточка игры и пустой Homebrew в круг не входят. */
static void cycle_section(int dir)
{
    static const Screen order[] = { SCREEN_CATALOG, SCREEN_SEARCH, SCREEN_WISHLIST, SCREEN_DOWNLOADS, SCREEN_LIBRARY, SCREEN_FILES, SCREEN_SETTINGS };
    int n = (int)(sizeof order / sizeof order[0]), cur = 0;
    Screen s = g_app.screen == SCREEN_ITEM ? g_app.item_from : g_app.screen;
    for (int i = 0; i < n; i++) if (order[i] == s) cur = i;
    open_screen(order[(cur + dir + n) % n]);
}

static void on_screen_key(int key)
{
    Screen s = g_app.screen;
    if (key == SDLK_LSHIFT || key == SDLK_RSHIFT) { cycle_section(key == SDLK_RSHIFT ? 1 : -1); return; }

    if (screens_key(key)) return;
    if (s == SCREEN_FILES) { if (!files_key(key)) open_screen(SCREEN_CATALOG); return; }

    if (s == SCREEN_DOWNLOADS) {
        int n = dl_count();
        if (key == SDLK_UP && g_app.sel > 0) g_app.sel--;
        else if (key == SDLK_DOWN && g_app.sel + 1 < n) g_app.sel++;
        else if (key == SDLK_RETURN && n) dl_pause(dl_get(g_app.sel));
        else if (key == SDLK_ESCAPE) open_screen(SCREEN_CATALOG);
        else if (key == SDLK_t && n) {
            /* удаление стирает скачанное — только по второму △ в течение 4 с */
            static uint32_t until;
            static int which = -1;
            if (which != g_app.sel || SDL_GetTicks() > until) {
                which = g_app.sel;
                until = SDL_GetTicks() + 4000;
                app_error("Удалить загрузку и скачанные файлы? Нажмите △ ещё раз");
                return;
            }
            which = -1;
            dl_remove(g_app.sel); app_status("Загрузка удалена"); if (g_app.sel >= dl_count()) g_app.sel = dl_count() - 1; if (g_app.sel < 0) g_app.sel = 0; }
        return;
    }

    if (s == SCREEN_SETTINGS) {
        if (key == SDLK_UP && g_app.sel > 0) g_app.sel--;
        else if (key == SDLK_DOWN && g_app.sel + 1 < screens_settings_rows()) g_app.sel++;
        else if (key == SDLK_RETURN || key == SDLK_LEFT || key == SDLK_RIGHT)
            screens_settings_toggle(g_app.sel, key == SDLK_LEFT ? -1 : 1);
        else if (key == SDLK_ESCAPE && screens_settings_back()) return;
    }

    if (key == SDLK_ESCAPE) open_screen(SCREEN_CATALOG);
}

/* musl внутри eboot: libc.threads_minus_1 (смещение 0xc в struct __libc). Потоки создаёт pthread
   системы, musl о них не знает и держит malloc/free без блокировок — отсюда порча кучи и вылеты
   при одновременной работе потоков загрузки. Взводим счётчик до первого потока. */
extern char __libc[];
static volatile int *const musl_threads_minus_1 = (volatile int *)(__libc + 0xc);

int main(int argc, char *argv[])
{
    *musl_threads_minus_1 = 1;
    setvbuf(stdout, NULL, _IONBF, 0);

    memset(&g_app, 0, sizeof g_app);
    g_app.screen = SCREEN_CATALOG;

    srand((unsigned)time(NULL) ^ (unsigned)SDL_GetTicks());   /* peer_id/DHT id не должны совпадать между запусками */
    fs_init();
    log_open();
    log_printf("musl threads_minus_1=%d (блокировки malloc включены)", *musl_threads_minus_1);
    cfg_load();
    wishlist_load();
    genres_load();
    crash_init();
    log_printf("jpgdec=%d pngdec=%d",
               sceSysmoduleLoadModule(ORBIS_SYSMODULE_JPEG_DEC),
               sceSysmoduleLoadModule(ORBIS_SYSMODULE_PNG_DEC));
    fw_detect();
    net_init();
    srv_start();

    log_printf("SDL_Init(0)");
    sceKernelUsleep(200000);
    int sdl_rc = SDL_Init(0);
    log_printf("SDL_Init=%d (%s)", sdl_rc, SDL_GetError());
    log_printf("SDL_VideoInit");
    sdl_rc = SDL_VideoInit(NULL);
    log_printf("SDL_VideoInit=%d (%s)", sdl_rc, SDL_GetError());
    log_printf("SDL_InitSubSystem(JOYSTICK)");
    sdl_rc = SDL_InitSubSystem(SDL_INIT_JOYSTICK);
    log_printf("joystick=%d (%s)", sdl_rc, SDL_GetError());

    SDL_ShowCursor(SDL_DISABLE);

    log_printf("CreateWindow");
    SDL_Window *win = SDL_CreateWindow(APP_TITLE, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                       1920, 1080, 0);
    if (!win) { log_printf("window: %s", SDL_GetError()); for (;;) sceKernelSleep(1); }

    log_printf("GetWindowSurface");
    SDL_Surface *fb = SDL_GetWindowSurface(win);
    if (!fb) { log_printf("GetWindowSurface failed"); for (;;) sceKernelSleep(1); }
    log_printf("winformat %s", SDL_GetPixelFormatName(SDL_GetWindowPixelFormat(win)));
    log_printf("surface %dx%d bpp %d fmt %s masks R%x G%x B%x A%x", fb ? fb->w : 0, fb ? fb->h : 0,
               fb ? fb->format->BytesPerPixel : 0, fb ? SDL_GetPixelFormatName(fb->format->format) : "?",
               fb ? fb->format->Rmask : 0, fb ? fb->format->Gmask : 0, fb ? fb->format->Bmask : 0,
               fb ? fb->format->Amask : 0);
    g_app.fb = fb;
    g_app.W = fb->w;
    g_app.H = fb->h;

    log_printf("ui_init");
    if (!ui_init(fb)) { log_printf("fonts failed"); }
    log_printf("ui ok");

    refresh_free();

    if (SDL_NumJoysticks() > 0) {
        pad = SDL_JoystickOpen(0);
        log_printf("joystick: %s", pad ? SDL_JoystickNameForIndex(0) : "open failed");
    }

    log_printf("start catalog");
    screens_start_catalog(1);
    screens_start_library();   /* метки «Установлено» в каталоге */
    dl_restore();
    log_printf("loop");

    uint32_t last_input = 0;
    int frame = 0;
    upd_check(true);

    while (!g_app.quit) {
        const char *um = upd_poll();
        if (um) { if (upd_state() == UPD_ERROR) app_error("%s", um); else app_status("%s", um); }
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) g_app.quit = true;
            else if (ev.type == SDL_KEYDOWN) { log_printf("sdl keydown %d", (int)ev.key.keysym.sym); on_screen_key(ev.key.keysym.sym); }
        }

        screens_poll_jobs();
        screens_settings_poll();
        files_poll();
        dl_poll();

        uint32_t now = SDL_GetTicks();
        /* Пока открыта системная клавиатура и полсекунды после неё геймпад наш не трогаем:
           иначе то же нажатие ✕, что выбрало букву или закрыло клавиатуру, откроет её снова. */
        static uint32_t ime_guard;
        if (g_app.ime_open) ime_guard = now + 500;
        bool pad_blocked = now < ime_guard;
        /* Крестовина как клавиатура: шаг сразу при нажатии, автоповтор — только если держать
           дольше 400 мс, дальше раз в 120 мс. Без паузы обычное нажатие (~200 мс) давало два шага. */
        /* диагностика «фантомных» нажатий: каждое изменение кнопок, крестовины и стиков в лог */
        if (pad && g_cfg.debug) {
            static uint32_t raw_prev;
            static int hat_raw_prev, ax_prev[6];
            uint32_t raw = 0;
            int nb = SDL_JoystickNumButtons(pad);
            for (int b = 0; b < nb && b < 32; b++) if (SDL_JoystickGetButton(pad, b)) raw |= 1u << b;
            int hr = SDL_JoystickGetHat(pad, 0);
            if (raw != raw_prev || hr != hat_raw_prev) log_printf("pad raw buttons=0x%x hat=%d", raw, hr);
            raw_prev = raw; hat_raw_prev = hr;
            for (int a = 0; a < 6 && a < SDL_JoystickNumAxes(pad); a++) {
                int v = SDL_JoystickGetAxis(pad, a);
                if (abs(v - ax_prev[a]) > 12000) { log_printf("pad axis %d = %d", a, v); ax_prev[a] = v; }
            }
        }
        static int hat_prev = -1;
        int d = hat_dir();
        if (pad_blocked) {
            for (int b = 0; b < 20; b++) btn(b);   /* только обновляем «предыдущее» состояние кнопок */
            hat_prev = d;                          /* зажатое во время клавиатуры не должно сработать */
        } else if (d != hat_prev) {
            hat_prev = d;
            if (d >= 0) { on_screen_key(DIR_KEYS[d]); last_input = now + 400; }
        } else if (d >= 0 && (int32_t)(now - last_input) >= 0) {
            on_screen_key(DIR_KEYS[d]);
            last_input = now + 120;
        }
        int sk = srv_take_key();
        if (sk) log_printf("key %d screen %d sel %d", sk, g_app.screen, g_app.sel);
        switch (sk) {
        case 1: on_screen_key(SDLK_UP); break;
        case 2: on_screen_key(SDLK_DOWN); break;
        case 3: on_screen_key(SDLK_RETURN); break;
        case 4: if (g_app.ime_open) sceImeDialogAbort(); else on_screen_key(SDLK_ESCAPE); break;   /* отладка: клавиатуру PS4 с Mac иначе не закрыть */
        case 5: on_screen_key(SDLK_t); break;
        case 10: on_screen_key(SDLK_s); break;
        case 11: on_screen_key(SDLK_PAGEUP); break;
        case 12: on_screen_key(SDLK_PAGEDOWN); break;
        case 6: on_screen_key(SDLK_LEFT); break;
        case 7: on_screen_key(SDLK_RIGHT); break;
        case 8: on_screen_key(SDLK_LSHIFT); break;
        case 9: on_screen_key(SDLK_RSHIFT); break;
        default: break;
        }

        char sq[96];
        if (srv_take_search(sq, sizeof sq)) screens_search(sq);

        if (srv_take_shot()) {
            char p[64];
            snprintf(p, sizeof p, "/data/ps4hub/shot_%d.bmp", (int)SDL_GetTicks());
            log_printf("shot %s %d", p, ui_save_bmp(p));
        }

        if (pad_blocked) goto pad_done;
        if (btn(0)) on_screen_key(SDLK_RETURN);
        if (btn(1)) on_screen_key(SDLK_ESCAPE);
        if (btn(2)) on_screen_key(SDLK_s);   /* □ — поиск */
        if (btn(3)) on_screen_key(SDLK_t);   /* △ — обновить / удалить */
        if (btn(18)) on_screen_key(SDLK_PAGEUP);     /* L2 (OpenOrbis SDL2 ds4_map[18] = ORBIS_PAD_BUTTON_L2) */
        if (btn(19)) on_screen_key(SDLK_PAGEDOWN);   /* R2 (OpenOrbis SDL2 ds4_map[19] = ORBIS_PAD_BUTTON_R2) */
        if (btn(4)) on_screen_key(SDLK_LSHIFT);
        if (btn(5)) on_screen_key(SDLK_RSHIFT);
pad_done:;

        uint32_t t0 = SDL_GetTicks();
        ui_draw();
        uint32_t t1 = SDL_GetTicks();
        SDL_UpdateWindowSurface(win);
        if (g_cfg.debug && frame % 30 == 0) log_printf("frame %d draw=%u update=%u", frame, t1 - t0, SDL_GetTicks() - t1);
        frame++;
        if (g_cfg.debug && (frame < 120 || frame % 300 == 0)) log_printf("alive %d", frame);
        if (frame % 600 == 0) refresh_free();   /* место меняется по ходу загрузок */

        sceKernelUsleep(16000);
    }

    SDL_Quit();
    sceSystemServiceLoadExec("exit", NULL);
    return 0;
}
