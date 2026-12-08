#pragma once
#include <stddef.h>

#define HTTP_UA "Mozilla/5.0 (PlayStation 4) PS4Hub/" "0.10"

int http_global_init(int memid);

typedef int (*HttpSink)(void *ud, const char *data, size_t len);

/* Загрузить в память. Возвращает код HTTP (200 и т.п.) или <0. */
int http_get_mem(const char *url, char **out, size_t *out_len, size_t max_body);

/* POST формы (тело уже закодировано: a=2&query=...). */
int http_post_mem(const char *url, const char *form, char **out, size_t *out_len, size_t max_body);

/* Скачать потоком. */
int http_get_stream(const char *url, HttpSink sink, void *ud, size_t *got);

