#pragma once
#include <stddef.h>
#include <stdint.h>

typedef enum { BEN_INT, BEN_STR, BEN_LIST, BEN_DICT } BenType;

typedef struct BenNode BenNode;
struct BenNode {
    BenType type;
    int64_t num;
    char   *str;
    size_t  len;
    BenNode *child;     /* первый элемент списка/словаря */
    BenNode *next;
    char   *key;        /* для элементов словаря */
    const char *raw;    /* исходные байты узла — для info_hash */
    size_t  raw_len;
};

BenNode *ben_parse(const char *data, size_t len);
void     ben_free(BenNode *n);
BenNode *ben_dict_get(const BenNode *dict, const char *key);

typedef struct {
    char *buf;
    size_t len, cap;
} BenBuf;

void ben_write_str(BenBuf *b, const char *s, size_t len);
