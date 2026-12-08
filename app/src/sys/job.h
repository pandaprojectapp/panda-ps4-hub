#pragma once
#include <stdbool.h>
#include <SDL.h>

/* Потокобезопасная задача в отдельном потоке. */
typedef struct Job Job;

Job  *job_start(void *(*fn)(void *), void *arg);
bool  job_running(Job *job);
void *job_result(Job *job);        /* владение результатом у вызывающего */
void  job_destroy(Job *job);

SDL_Thread *thread_big(SDL_ThreadFunction fn, const char *name, void *arg);
/* 256 КБ стека — для многочисленных сетевых воркеров без больших локальных буферов. */
SDL_Thread *thread_small(SDL_ThreadFunction fn, const char *name, void *arg);
