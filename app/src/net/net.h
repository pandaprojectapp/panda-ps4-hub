#pragma once
#include <stdbool.h>
#include <stddef.h>

bool net_init(void);
bool net_resolve(const char *host, unsigned *addr_be);
int  net_connect(const char *host, int port, int timeout_ms);

struct sockaddr_in;
/* TCP connect к адресу с таймаутом; -1 и errno при ошибке. */
int  net_connect_sa(const struct sockaddr_in *sa, int timeout_ms);
/* Не слать SIGPIPE при записи в закрытый сокет. */
void net_nosigpipe(int fd);
/* Адреса своей /24, где открыт TCP-порт (445 — SMB, 2049 — NFS). Блокирует на ~3 с; -1 — нет сети. */
int  net_scan_port(int port, char out[][16], int max);
/* Почему не открылся url: нет сети / не находится адрес / сайт не отвечает / отвечает, но с ошибкой.
   Блокирует до ~10 с — звать только из фоновых задач. */
void net_why(const char *url, char *out, size_t n);
