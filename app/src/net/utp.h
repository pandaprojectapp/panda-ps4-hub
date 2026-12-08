#pragma once
#include <stdint.h>

/* uTP (BEP 29) — BitTorrent поверх UDP. Многие пиры за NAT доступны только так.
 * Каждое соединение отдаётся наружу обычным TCP-сокетом через пару на 127.0.0.1,
 * поэтому код пира работает с ним как с любым другим fd. */

struct sockaddr_in;
typedef void (*UtpAcceptFn)(int fd, const struct sockaddr_in *from);

/* Слушает UDP-порт и запускает поток движка. Повторный вызов — no-op. */
int utp_init(uint16_t port, UtpAcceptFn on_accept);

/* Исходящее соединение; fd или -1 (нет ответа за timeout_ms / движок не запущен). */
int utp_connect(const struct sockaddr_in *sa, int timeout_ms);

/* Счётчики с запуска (conns и buffered — текущие). */
typedef struct {
    uint32_t rx, tx, retrans;     /* пакетов принято / отправлено / повторено */
    uint32_t ooo, dup, beyond;    /* данные не по порядку / повторно / за окном */
    uint32_t wnd0;                /* раз объявили нулевое окно (пир не успевает читать) */
    uint32_t conns, buffered;     /* живых соединений; байт ждёт чтения пиром */
} UtpStats;
void utp_stats(UtpStats *out);
