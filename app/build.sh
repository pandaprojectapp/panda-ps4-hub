#!/bin/sh
# Сборка PS4 Hub. Пути к инструментам — через переменные окружения.
set -e
export OO_PS4_TOOLCHAIN="${OO_PS4_TOOLCHAIN:-$HOME/ps4-dev/toolchain}"
export LLVM_DIR="${LLVM_DIR:-$HOME/ps4-dev/llvm/bin}"
export MBEDTLS_DIR="${MBEDTLS_DIR:-$HOME/ps4-dev/mbedtls-2.28.10}"
exec make -j8 "$@"
