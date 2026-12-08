#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Пиры в compact-формате: 4 байта IP + 2 байта порт (сетевой порядок). */
int peers_add(char peers[][6], int n, int max, const char *p6);

/* UDP-трекер (BEP 15). Возвращает новое число пиров. */
int udp_announce(const char *url, const unsigned char ih[20], const char *peer_id,
                 uint64_t left, char peers[][6], int n, int max);

/* Поиск пиров в DHT (BEP 5) по info_hash, не дольше budget_ms. */
int dht_get_peers(const unsigned char ih[20], char peers[][6], int n, int max,
                  int budget_ms, volatile bool *stop);
