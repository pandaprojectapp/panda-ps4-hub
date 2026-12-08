#!/bin/sh
set -eu
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

cat > "$TMP/SDL.h" << 'EOF'
#pragma once
#include <stdint.h>
typedef uint32_t Uint32;
typedef struct { int x, y, w, h; } SDL_Rect;
typedef struct SDL_Surface SDL_Surface;
typedef struct SDL_Thread SDL_Thread;
typedef struct SDL_mutex SDL_mutex;
EOF

cc -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -Wno-unused-parameter \
    -I"$TMP" -I"$ROOT/app/src" \
    "$ROOT/app/tests/catalog_features_test.c" \
    "$ROOT/app/src/sys/wishlist.c" \
    "$ROOT/app/src/catalog/genres.c" \
    "$ROOT/app/src/catalog/lg.c" \
    -o "$TMP/test_bin"
"$TMP/test_bin" "$ROOT/app/assets/genres.tsv"
