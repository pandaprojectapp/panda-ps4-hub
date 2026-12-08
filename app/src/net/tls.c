#include <stdio.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <time.h>
#include <sys/socket.h>
#include <SDL.h>

#include <orbis/libkernel.h>

#include "mbedtls/ssl.h"
#include "mbedtls/entropy.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/x509_crt.h"
#include "mbedtls/error.h"

#include "net/tls.h"
#include "sys/log.h"
#include "app.h"

static SDL_mutex *s_lock;
static SDL_SpinLock s_tls_init;
void tls_global_init(void)
{
    SDL_AtomicLock(&s_tls_init);
    if (!s_lock) s_lock = SDL_CreateMutex();
    SDL_AtomicUnlock(&s_tls_init);
}
static void tls_lock(void) { tls_global_init(); SDL_LockMutex(s_lock); }
static void tls_unlock(void) { SDL_UnlockMutex(s_lock); }

struct TlsConn {
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config  conf;
    int fd;
};

static mbedtls_x509_crt s_ca;
static bool s_ca_loaded;
static mbedtls_entropy_context s_entropy;
static mbedtls_ctr_drbg_context s_drbg;
static bool s_rng_ready;

int mbedtls_hardware_poll(void *data, unsigned char *output, size_t len, size_t *olen)
{
    (void)data;
    size_t done = 0;
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd >= 0) {
        ssize_t r = read(fd, output, len);
        if (r > 0) done = (size_t)r;
        close(fd);
    }
    if (done < len) {
        extern void sceRandomGetRandomNumber(void *, size_t);
        sceRandomGetRandomNumber(output + done, len - done);
        done = len;
    }
    *olen = done;
    return 0;
}

static int bio_send(void *ctx, const unsigned char *buf, size_t len)
{
    TlsConn *c = ctx;
    ssize_t r = send(c->fd, buf, len, 0);
    if (r < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) return MBEDTLS_ERR_SSL_WANT_WRITE;
        return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    }
    return (int)r;
}

static int bio_recv(void *ctx, unsigned char *buf, size_t len)
{
    TlsConn *c = ctx;
    ssize_t r = recv(c->fd, buf, len, 0);
    if (r < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) return MBEDTLS_ERR_SSL_WANT_READ;
        return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    }
    if (r == 0) return MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY;
    return (int)r;
}

static bool load_ca(void)
{
    if (s_ca_loaded) return true;
    mbedtls_x509_crt_init(&s_ca);
    FILE *f = fopen(HUB_ROOT "/cacert.pem", "rb");   /* копия из assets: /app0 не виден в окне GoldHEN */
    if (!f) { log_printf("cacert.pem not found"); return false; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return false; }
    sz = (long)fread(buf, 1, (size_t)sz, f);
    buf[sz] = 0;
    fclose(f);
    int rc = mbedtls_x509_crt_parse(&s_ca, buf, (size_t)sz + 1);
    free(buf);
    if (rc < 0) { log_printf("ca parse %d", rc); return false; }
    s_ca_loaded = true;
    return true;
}

static bool rng_ready(void)
{
    if (s_rng_ready) return true;
    const char *pers = "ps4hub";
    mbedtls_entropy_init(&s_entropy);
    mbedtls_ctr_drbg_init(&s_drbg);
    if (mbedtls_ctr_drbg_seed(&s_drbg, mbedtls_entropy_func, &s_entropy,
                              (const unsigned char *)pers, strlen(pers)) != 0)
        return false;
    s_rng_ready = true;
    return true;
}

/* Часы PS4 часто сбиты (дата раньше выдачи сертификата → verify 0x200, каталог не грузится).
   Даты не проверяем, цепочку и имя хоста — проверяем. */
static int verify_cb(void *p, mbedtls_x509_crt *crt, int depth, uint32_t *flags)
{
    (void)p; (void)crt; (void)depth;
    const uint32_t dates = MBEDTLS_X509_BADCERT_FUTURE | MBEDTLS_X509_BADCERT_EXPIRED;
    static bool warned;
    if ((*flags & dates) && !warned) { warned = true; log_printf("tls: дата сертификата вне срока — проверьте дату и время на консоли"); }
    *flags &= ~dates;
    return 0;
}

static int locked_rng(void *ctx, unsigned char *out, size_t len)
{
    tls_lock();
    int rc = mbedtls_ctr_drbg_random(ctx, out, len);
    tls_unlock();
    return rc;
}

TlsConn *tls_open(int fd, const char *host)
{
    tls_lock();
    bool ready = load_ca() && rng_ready();
    tls_unlock();
    log_printf("tls start %s", host);
    if (!ready) { log_printf("tls prep fail"); return NULL; }

    TlsConn *c = calloc(1, sizeof *c);
    if (!c) return NULL;
    c->fd = fd;
    mbedtls_ssl_init(&c->ssl);
    mbedtls_ssl_config_init(&c->conf);

    if (mbedtls_ssl_config_defaults(&c->conf, MBEDTLS_SSL_IS_CLIENT,
                                    MBEDTLS_SSL_TRANSPORT_STREAM,
                                    MBEDTLS_SSL_PRESET_DEFAULT) != 0) goto fail;
    mbedtls_ssl_conf_authmode(&c->conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&c->conf, &s_ca, NULL);
    mbedtls_ssl_conf_verify(&c->conf, verify_cb, NULL);
    mbedtls_ssl_conf_rng(&c->conf, locked_rng, &s_drbg);

    if (mbedtls_ssl_setup(&c->ssl, &c->conf) != 0) goto fail;
    if (mbedtls_ssl_set_hostname(&c->ssl, host) != 0) goto fail;
    mbedtls_ssl_set_bio(&c->ssl, c, bio_send, bio_recv, NULL);

    int rc;
    while ((rc = mbedtls_ssl_handshake(&c->ssl)) != 0) {
        if (rc != MBEDTLS_ERR_SSL_WANT_READ && rc != MBEDTLS_ERR_SSL_WANT_WRITE) {
            char err[128];
            mbedtls_strerror(rc, err, sizeof err);
            log_printf("tls handshake %s: %d (%s), verify 0x%x", host, rc, err,
                       (unsigned)mbedtls_ssl_get_verify_result(&c->ssl));
            goto fail;
        }
    }
    return c;

fail:
    mbedtls_ssl_free(&c->ssl);
    mbedtls_ssl_config_free(&c->conf);
    free(c);
    return NULL;
}

int tls_read(TlsConn *c, void *buf, size_t len)
{
    int rc;
    do { rc = mbedtls_ssl_read(&c->ssl, buf, len); }
    while (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE);
    return rc;
}

int tls_write(TlsConn *c, const void *buf, size_t len)
{
    int rc;
    do { rc = mbedtls_ssl_write(&c->ssl, buf, len); }
    while (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE);
    return rc;
}

void tls_close(TlsConn *c)
{
    if (!c) return;
    mbedtls_ssl_close_notify(&c->ssl);
    mbedtls_ssl_free(&c->ssl);
    mbedtls_ssl_config_free(&c->conf);
    free(c);
}
