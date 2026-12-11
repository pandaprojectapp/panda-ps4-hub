#include <SDL.h>
#include <stdarg.h>
#include <stdio.h>
#include <sys/stat.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <orbis/libkernel.h>

#include "sys/job.h"
#include "sys/log.h"
#include "sys/fs.h"
#include "app.h"

static FILE *s_log;
static SDL_mutex *s_log_mutex;

void log_open(void)
{
    if (!s_log_mutex) s_log_mutex = SDL_CreateMutex();
    bool big = fs_size(HUB_LOG) > 2 * 1024 * 1024;
    s_log = fopen(HUB_LOG, big ? "w" : "a");   /* лог не растёт бесконечно */
    log_printf("--- " APP_TITLE " %s start ---", APP_VERSION);
}

void log_printf(const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);

    SDL_LockMutex(s_log_mutex);
    if (s_log) {
        fprintf(s_log, "[%u] %s\n", (unsigned)SDL_GetTicks(), buf);
        fflush(s_log);
        if (ftell(s_log) > 4L * 1024 * 1024) s_log = freopen(HUB_LOG, "w", s_log);   /* долгая сессия (установка, раздача) — начинаем лог заново */
    }
    SDL_UnlockMutex(s_log_mutex);
    /* SDL_Log не зовём: порт SDL для PS4 печатает строку как формат printf, и «%20n» из URL
       (пробел + n) писал в память — CE-34878-0 */
}

/* ---- задачи ---- */

struct Job {
    SDL_Thread *thread;
    SDL_mutex  *mutex;
    void *(*fn)(void *);
    void       *arg;
    void       *result;
    bool        done;
};

static int job_trampoline(void *ud)
{
    Job *j = ud;
    void *r = j->fn(j->arg);
    SDL_LockMutex(j->mutex);
    j->result = r;
    j->done   = true;
    SDL_UnlockMutex(j->mutex);
    return 0;
}

Job *job_start(void *(*fn)(void *), void *arg)
{
    Job *j = calloc(1, sizeof *j);
    j->fn = fn;
    j->arg = arg;
    j->mutex = SDL_CreateMutex();
    j->thread = thread_big(job_trampoline, "job", j);
    if (!j->thread) {
        j->done = true;
        j->result = NULL;   /* вызывающие трактуют NULL как ошибку; -1 раньше разыменовывался и ронял приложение */
    }
    return j;
}

bool job_running(Job *j)
{
    if (!j) return false;
    SDL_LockMutex(j->mutex);
    bool d = j->done;
    SDL_UnlockMutex(j->mutex);
    return !d;
}

void *job_result(Job *j)
{
    if (!j) return NULL;
    SDL_LockMutex(j->mutex);
    void *r = j->result;
    SDL_UnlockMutex(j->mutex);
    return r;
}

void job_destroy(Job *j)
{
    if (!j) return;
    if (j->thread) SDL_WaitThread(j->thread, NULL);
    SDL_DestroyMutex(j->mutex);
    free(j);
}

static SDL_Thread *thread_sized(SDL_ThreadFunction fn, const char *name, void *arg, size_t stack)
{
    SDL_Thread *t = SDL_CreateThreadWithStackSize(fn, name, stack, arg);
    if (!t) {
        size_t avail = 0;
        sceKernelAvailableFlexibleMemorySize((size_t)&avail);
        log_printf("thread '%s' не создан: %s; flexible free %zu KB", name, SDL_GetError(), avail >> 10);
    }
    return t;
}

SDL_Thread *thread_big(SDL_ThreadFunction fn, const char *name, void *arg)
{
    return thread_sized(fn, name, arg, 1024 * 1024);
}

SDL_Thread *thread_small(SDL_ThreadFunction fn, const char *name, void *arg)
{
    return thread_sized(fn, name, arg, 256 * 1024);
}
