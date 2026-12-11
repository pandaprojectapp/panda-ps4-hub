#!/bin/sh
# Проверка подбора PKG (inst_plan) на компьютере. install.c/fw.c тянут заголовки PS4 SDK,
# поэтому берём из них только чистые функции подбора и прошивок.
set -e
cd "$(dirname "$0")/.."
T=$(mktemp -d)
{ printf '#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n#include <strings.h>\n#include <stdbool.h>\n#include <stdint.h>\n'
  printf 'int fw_parse(const char *s);\nbool fw_range_supports(const char *range, int fw100);\n'
  awk '/^int fw_parse/{f=1} f; f&&/^bool fw_range_supports/{g=1} g&&/^}/{exit}' src/sys/fw.c
  awk '/Update1.12», «Patch1.01»/{f=1} f; f&&/^int inst_plan/{g=1} g&&/^}/{exit}' src/install/install.c
} > "$T/plan.c"
cc -w -Isrc -include stdint.h tests/plan_test.c "$T/plan.c" -o "$T/t"
"$T/t"; RC=$?
rm -rf "$T"
exit $RC
