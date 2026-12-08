#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <unistd.h>
#include <fcntl.h>
#include "sys/exfat.h"
static int wr(void *ctx, uint64_t sec, const void *buf, uint32_t n)
{ int fd = *(int*)ctx; return pwrite(fd, buf, (size_t)n * 512, (off_t)(sec * 512)) == (ssize_t)n * 512 ? 0 : -1; }
int main(int argc, char **argv)
{
    unsigned long long mb = strtoull(argv[2], 0, 10);
    int fd = open(argv[1], O_RDWR | O_CREAT | O_TRUNC, 0644);
    ftruncate(fd, (off_t)(mb << 20));
    int rc = exfat_format((mb << 20) / 512, "PS4HUB", 0x12345678, wr, &fd, 0, 0);
    close(fd); printf("format rc=%d\n", rc); return rc;
}
