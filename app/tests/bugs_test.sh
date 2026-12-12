#!/bin/sh
# Регрессионные хостовые тесты исправленных багов: sh app/tests/bugs_test.sh
set -e
cd "$(dirname "$0")/.."
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
mkdir -p "$T/orbis" "$T/net" "$T/sys"
cat > "$T/orbis/libkernel.h" <<'EOF'
#pragma once
#include <stddef.h>
#include <stdint.h>
static inline uint32_t sceKernelLoadStartModule(const char*a,size_t b,const void*c,uint32_t d,void*e,void*f){(void)a;(void)b;(void)c;(void)d;(void)e;(void)f;return 0;}
static inline int sceKernelDlsym(int h,const char*s,void**a){(void)h;(void)s;(void)a;return -1;}
EOF
echo '#pragma once' > "$T/net/rpi.h"
echo 'int rpi_install(const char*,void(*)(void*,int),void*,const char*,long long,const char*,const char*);' >> "$T/net/rpi.h"
echo 'unsigned rpi_last_error(void);' >> "$T/net/rpi.h"
cat > "$T/sys/fw.h" <<'EOF'
#pragma once
#include <stdbool.h>
bool fw_range_supports(const char*, int);
int fw_major(void);
int fw_minor(void);
const char *fw_str(void);
EOF
echo '#pragma once' > "$T/sys/log.h"
echo 'void log_printf(const char *f, ...);' >> "$T/sys/log.h"
cat > "$T/sys/fs.h" <<'EOF'
#pragma once
long long fs_size(const char *path);
EOF
cat > "$T/sys/vfs.h" <<'EOF'
#pragma once
typedef struct VfsFile VfsFile;
enum { VFS_READ, VFS_WRITE, VFS_UPDATE };
VfsFile *vfs_open(const char *path, int mode, char *err, int errsz);
int vfs_pread(VfsFile *f, void *buf, int len, long long off);
long long vfs_size(const char *path);
void vfs_close(VfsFile *f);
EOF
cat > "$T/sys/goldhen.h" <<'EOF'
#pragma once
#include <stdbool.h>
bool gh_enter(void);
void gh_leave(void);
EOF
{ echo '#include <stdbool.h>'; echo '#include <stdlib.h>'
  sed -n '/^int fw_parse(const/,/^}/p;/^bool fw_range_supports/,/^}/p' src/sys/fw.c; } > "$T/fw.c"

cc -Wall -Wextra -Wno-unused-parameter -I"$T" -Isrc tests/bugs_test.c "$T/fw.c" src/install/install.c src/bt/bencode.c src/net/url.c -o "$T/t"
"$T/t"
cc -Wall -Wextra -Wno-unused-parameter -Isrc tests/exfat_fmt.c src/sys/exfat.c -o "$T/exfat"
