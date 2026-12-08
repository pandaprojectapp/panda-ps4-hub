#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#include "bt/bencode.h"

static BenNode *parse_node(const char **p, const char *end, int depth);
static BenNode *parse_node_inner(const char **p, const char *end, int depth);


static BenNode *node_new(BenType t)
{
    BenNode *n = calloc(1, sizeof *n);
    if (n) n->type = t;
    return n;
}

static int parse_int(const char **p, const char *end, int64_t *out)
{
    int neg = 0;
    if (*p < end && **p == '-') { neg = 1; (*p)++; }
    int64_t v = 0;
    int digits = 0;
    while (*p < end && **p >= '0' && **p <= '9') {
        v = v * 10 + (**p - '0');
        (*p)++; digits++;
    }
    if (!digits) return -1;
    *out = neg ? -v : v;
    return 0;
}

static BenNode *parse_node(const char **p, const char *end, int depth)
{
    const char *start = *p;
    BenNode *n = parse_node_inner(p, end, depth);
    if (n) { n->raw = start; n->raw_len = (size_t)(*p - start); }
    return n;
}

static BenNode *parse_node_inner(const char **p, const char *end, int depth)
{
    if (depth > 64 || *p >= end) return NULL;
    char c = **p;

    if (c == 'i') {
        (*p)++;
        int64_t v;
        if (parse_int(p, end, &v) != 0) return NULL;
        if (*p >= end || **p != 'e') return NULL;
        (*p)++;
        BenNode *n = node_new(BEN_INT);
        if (!n) return NULL;
        n->num = v;
        return n;
    }

    if (c == 'l') {
        (*p)++;
        BenNode *n = node_new(BEN_LIST), *tail = NULL;
        if (!n) return NULL;
        while (*p < end && **p != 'e') {
            BenNode *c2 = parse_node(p, end, depth + 1);
            if (!c2) { ben_free(n); return NULL; }
            if (tail) tail->next = c2; else n->child = c2;
            tail = c2;
        }
        if (*p >= end) { ben_free(n); return NULL; }
        (*p)++;
        return n;
    }

    if (c == 'd') {
        (*p)++;
        BenNode *n = node_new(BEN_DICT), *tail = NULL;
        if (!n) return NULL;
        while (*p < end && **p != 'e') {
            int64_t klen;
            if (parse_int(p, end, &klen) != 0 || klen < 0) { ben_free(n); return NULL; }
            if (*p >= end || **p != ':') { ben_free(n); return NULL; }
            (*p)++;
            if ((size_t)(end - *p) < (size_t)klen) { ben_free(n); return NULL; }
            char *key = malloc((size_t)klen + 1);
            if (!key) { ben_free(n); return NULL; }
            memcpy(key, *p, (size_t)klen);
            key[klen] = 0;
            *p += klen;

            BenNode *v = parse_node(p, end, depth + 1);
            if (!v) { free(key); ben_free(n); return NULL; }
            v->key = key;
            if (tail) tail->next = v; else n->child = v;
            tail = v;
        }
        if (*p >= end) { ben_free(n); return NULL; }
        (*p)++;
        return n;
    }

    if (c >= '0' && c <= '9') {
        int64_t len;
        if (parse_int(p, end, &len) != 0 || len < 0) return NULL;
        if (*p >= end || **p != ':') return NULL;
        (*p)++;
        if ((size_t)(end - *p) < (size_t)len) return NULL;
        BenNode *n = node_new(BEN_STR);
        if (!n) return NULL;
        n->str = malloc((size_t)len + 1);
        if (!n->str) { free(n); return NULL; }
        memcpy(n->str, *p, (size_t)len);
        n->str[len] = 0;
        n->len = (size_t)len;
        *p += len;
        return n;
    }

    return NULL;
}

BenNode *ben_parse(const char *data, size_t len)
{
    const char *p = data, *end = data + len;
    BenNode *n = parse_node(&p, end, 0);
    return n;
}

void ben_free(BenNode *n)
{
    while (n) {
        BenNode *next = n->next;
        free(n->str);
        free(n->key);
        ben_free(n->child);
        free(n);
        n = next;
    }
}

BenNode *ben_dict_get(const BenNode *dict, const char *key)
{
    if (!dict || dict->type != BEN_DICT) return NULL;
    for (BenNode *c = dict->child; c; c = c->next)
        if (c->key && !strcmp(c->key, key)) return c;
    return NULL;
}

/* ---------- сериализация ---------- */

void ben_buf_add(BenBuf *b, const char *s, size_t n)
{
    if (b->len + n + 1 > b->cap) {
        size_t nc = (b->cap ? b->cap * 2 : 4096) + n;
        char *nb = realloc(b->buf, nc);
        if (!nb) return;
        b->buf = nb;
        b->cap = nc;
    }
    memcpy(b->buf + b->len, s, n);
    b->len += n;
    b->buf[b->len] = 0;
}

static void encode_node(const BenNode *n, BenBuf *b)
{
    char tmp[32];
    switch (n->type) {
    case BEN_INT:
        snprintf(tmp, sizeof tmp, "i%llde", (long long)n->num);
        ben_buf_add(b, tmp, strlen(tmp));
        break;
    case BEN_STR:
        snprintf(tmp, sizeof tmp, "%zu:", n->len);
        ben_buf_add(b, tmp, strlen(tmp));
        ben_buf_add(b, n->str, n->len);
        break;
    case BEN_LIST:
        ben_buf_add(b, "l", 1);
        for (const BenNode *c = n->child; c; c = c->next) encode_node(c, b);
        ben_buf_add(b, "e", 1);
        break;
    case BEN_DICT:
        ben_buf_add(b, "d", 1);
        for (const BenNode *c = n->child; c; c = c->next) {
            snprintf(tmp, sizeof tmp, "%zu:", strlen(c->key));
            ben_buf_add(b, tmp, strlen(tmp));
            ben_buf_add(b, c->key, strlen(c->key));
            encode_node(c, b);
        }
        ben_buf_add(b, "e", 1);
        break;
    }
}

void bt_ben_encode(const BenNode *n, BenBuf *b) { encode_node(n, b); }
