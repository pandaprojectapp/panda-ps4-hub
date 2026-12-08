/* cc tests/update_test.c -o /tmp/u && /tmp/u — сравнение версий обновлятора (копия upd_vercmp из src/sys/update.c — меняете там, меняйте и тут) */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int upd_vercmp(const char *a, const char *b)
{
    for (int i = 0; i < 3; i++) {
        long x = strtol(a, (char **)&a, 10), y = strtol(b, (char **)&b, 10);
        if (x != y) return x < y ? -1 : 1;
        if (*a == '.') a++;
        if (*b == '.') b++;
    }
    return 0;
}
int main(void)
{
    assert(upd_vercmp("3.0", "3.0") == 0);
    assert(upd_vercmp("3.0.1", "3.0") > 0);
    assert(upd_vercmp("3.0", "3.0.1") < 0);
    assert(upd_vercmp("3.10", "3.9") > 0);
    assert(upd_vercmp("2.0.2", "3.0") < 0);
    puts("update ok");
    return 0;
}
