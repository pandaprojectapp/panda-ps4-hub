#!/bin/sh
# Проверка подбора PKG из раздачи (inst_plan) на хосте: sh app/tests/run.sh
set -e
cd "$(dirname "$0")/.."
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
mkdir -p "$T/sys" "$T/net" "$T/orbis"
cat > "$T/orbis/libkernel.h" <<'EOF'
#pragma once
#include <stddef.h>
#include <stdint.h>
static inline uint32_t sceKernelLoadStartModule(const char*a,size_t b,const void*c,uint32_t d,void*e,void*f){(void)a;(void)b;(void)c;(void)d;(void)e;(void)f;return 0;}
static inline int sceKernelDlsym(int h,const char*s,void**a){(void)h;(void)s;(void)a;return -1;}
EOF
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
echo '#pragma once' > "$T/net/rpi.h"
echo 'int rpi_install(const char*,void(*)(void*,int),void*,const char*,long long,const char*,const char*);' >> "$T/net/rpi.h"
echo 'unsigned rpi_last_error(void);' >> "$T/net/rpi.h"
{ echo '#include <stdbool.h>'; echo '#include <stdlib.h>'
  sed -n '/^int fw_parse(const/,/^}/p;/^bool fw_range_supports/,/^}/p' src/sys/fw.c; } > "$T/fw.c"
cat > "$T/stubs.c" <<'EOF'
#include <stddef.h>
#include <stdbool.h>
long long fs_size(const char *p) { (void)p; return -1; }
int fw_major(void) { return 9; }
int fw_minor(void) { return 0; }
const char *fw_str(void) { return "9.00"; }
void log_printf(const char *f, ...) { (void)f; }
int rpi_install(const char *a, void (*cb)(void*,int), void *ud, const char *d, long long s, const char *c1, const char *c2) { (void)c1;(void)c2;(void)a;(void)cb;(void)ud;(void)d;(void)s; return 0; }
unsigned rpi_last_error(void) { return 0; }
void *vfs_open(const char *p, int m, char *e, int es) { (void)p;(void)m;(void)e;(void)es; return NULL; }
int vfs_pread(void *f, void *b, int l, long long o) { (void)f;(void)b;(void)l;(void)o; return -1; }
long long vfs_size(const char *p) { (void)p; return 0; }
void vfs_close(void *f) { (void)f; }
bool gh_enter(void) { return false; }
void gh_leave(void) {}
EOF
cc -w -I"$T" -Isrc tests/plan_test.c "$T/fw.c" "$T/stubs.c" src/install/install.c -o "$T/t" && "$T/t"
