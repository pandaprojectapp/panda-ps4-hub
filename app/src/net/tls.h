#pragma once
#include <stddef.h>

typedef struct TlsConn TlsConn;

void tls_global_init(void);

TlsConn *tls_open(int fd, const char *host);
int  tls_read(TlsConn *c, void *buf, size_t len);
int  tls_write(TlsConn *c, const void *buf, size_t len);
void tls_close(TlsConn *c);
