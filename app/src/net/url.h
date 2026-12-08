#pragma once

typedef struct {
    char scheme[8];
    char host[192];
    int  port;
    char path[1400];
} Url;

int url_parse(const char *url, Url *u);
/* Абсолютный URL из базы и относительного пути. */
void url_join(const char *base, const char *rel, char *out, int out_sz);
