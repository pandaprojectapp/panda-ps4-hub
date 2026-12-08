#!/bin/sh
# Форматирует файл-образ нашим exfat_format и проверяет его системным fsck_exfat (macOS).
# Ничего не пишет на реальные диски: образ подключается как виртуальный диск и отключается.
set -e
cd "$(dirname "$0")/.."
T=$(mktemp -d)
cc -Wall -Isrc tests/exfat_fmt.c src/sys/exfat.c -o "$T/fmt"
"$T/fmt" "$T/img" "${1:-300}"
DEV=$(hdiutil attach -imagekey diskimage-class=CRawDiskImage -nomount "$T/img" | head -1 | awk '{print $1}')
fsck_exfat -n "${DEV}s1" | tail -1
RC=$?
hdiutil detach "$DEV" >/dev/null
rm -rf "$T"
exit $RC
