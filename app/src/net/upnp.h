#pragma once
#include <stdbool.h>

/* Пробрасывает TCP- и UDP-порт на роутере через UPnP IGD (если роутер умеет). */
bool upnp_map_tcp(int port, const char *desc);
