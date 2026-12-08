#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>

#include "sys/config.h"
#include "sys/fs.h"
#include "sys/log.h"
#include "app.h"

#define CFG_PATH HUB_ROOT "/config.txt"

Config g_cfg;

void cfg_load(void)
{
    memset(&g_cfg, 0, sizeof g_cfg);
    g_cfg.bt_up = 2048;
    g_cfg.bt_conns = 20;
    g_cfg.dl_max = 2;
    g_cfg.seed_min = 60;
    g_cfg.bt_dht = g_cfg.bt_pex = g_cfg.bt_utp = g_cfg.bt_upnp = true;
    char *txt = fs_read_file(CFG_PATH, NULL);
    if (!txt) return;
    for (char *line = strtok(txt, "\r\n"); line; line = strtok(NULL, "\r\n")) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        const char *v = eq + 1;
        if (!strcmp(line, "dl_root") && !strncmp(v, "/mnt/usb", 8)) snprintf(g_cfg.dl_root, sizeof g_cfg.dl_root, "%s", v);
        else if (!strcmp(line, "keep_pkg")) g_cfg.keep_pkg = atoi(v) != 0;
        else if (!strcmp(line, "manual_inst")) g_cfg.manual_inst = atoi(v) != 0;
        else if (!strcmp(line, "debug")) g_cfg.debug = atoi(v) != 0;
        else if (!strcmp(line, "rt_pk")) cfg_set_rt_pk(v);
        else if (!strcmp(line, "bt_down")) g_cfg.bt_down = atoi(v) > 0 ? atoi(v) : 0;
        else if (!strcmp(line, "bt_up")) g_cfg.bt_up = atoi(v) < -1 ? -1 : atoi(v);
        else if (!strcmp(line, "bt_conns") && atoi(v) >= 1 && atoi(v) <= 40) g_cfg.bt_conns = atoi(v);
        else if (!strcmp(line, "bt_dht")) g_cfg.bt_dht = atoi(v) != 0;
        else if (!strcmp(line, "bt_pex")) g_cfg.bt_pex = atoi(v) != 0;
        else if (!strcmp(line, "bt_utp")) g_cfg.bt_utp = atoi(v) != 0;
        else if (!strcmp(line, "bt_upnp")) g_cfg.bt_upnp = atoi(v) != 0;
        else if (!strcmp(line, "dl_max") && atoi(v) >= 1 && atoi(v) <= 4) g_cfg.dl_max = atoi(v);
        else if (!strcmp(line, "seed_ratio") && atoi(v) >= -1) g_cfg.seed_ratio = atoi(v);
        else if (!strcmp(line, "seed_min") && atoi(v) >= 0) g_cfg.seed_min = atoi(v);
        else if (!strcmp(line, "dl_dir") && (v[0] == '/' || !strncmp(v, "net", 3))) snprintf(g_cfg.dl_dir, sizeof g_cfg.dl_dir, "%s", v);
        else {
            /* netN_поле; старые net_поле из 1.1.0 — это net0 */
            int i = 0;
            const char *f = NULL;
            if (!strncmp(line, "net_", 4)) f = line + 4;
            else if (!strncmp(line, "net", 3) && line[3] >= '0' && line[3] < '0' + NET_MAX && line[4] == '_') { i = line[3] - '0'; f = line + 5; }
            if (!f) continue;
            NetStore *n = &g_cfg.net[i];
            if (!strcmp(f, "type") && atoi(v) >= 0 && atoi(v) <= 2) n->type = atoi(v);
            else if (!strcmp(f, "host")) snprintf(n->host, sizeof n->host, "%s", v);
            else if (!strcmp(f, "path")) snprintf(n->path, sizeof n->path, "%s", v);
            else if (!strcmp(f, "user")) snprintf(n->user, sizeof n->user, "%s", v);
            else if (!strcmp(f, "pass")) snprintf(n->pass, sizeof n->pass, "%s", v);
        }
    }
    free(txt);
    log_printf("config: dl_root='%s' keep_pkg=%d debug=%d rt_pk=%s dl_dir='%s' net0=%d %s", g_cfg.dl_root, g_cfg.keep_pkg, g_cfg.debug, g_cfg.rt_pk[0] ? "задан" : "нет", g_cfg.dl_dir, g_cfg.net[0].type, g_cfg.net[0].host);
}

void cfg_save(void)
{
    char buf[4096];
    size_t n = 0;
    int w = snprintf(buf, sizeof buf, "dl_root=%s\ndl_dir=%s\nkeep_pkg=%d\nmanual_inst=%d\nrt_pk=%s\ndebug=%d\n"
                     "bt_down=%d\nbt_up=%d\nbt_conns=%d\nbt_dht=%d\nbt_pex=%d\nbt_utp=%d\nbt_upnp=%d\n"
                     "dl_max=%d\nseed_ratio=%d\nseed_min=%d\n",
                     g_cfg.dl_root, g_cfg.dl_dir, g_cfg.keep_pkg ? 1 : 0, g_cfg.manual_inst ? 1 : 0, g_cfg.rt_pk, g_cfg.debug ? 1 : 0,
                     g_cfg.bt_down, g_cfg.bt_up, g_cfg.bt_conns, g_cfg.bt_dht, g_cfg.bt_pex, g_cfg.bt_utp, g_cfg.bt_upnp,
                     g_cfg.dl_max, g_cfg.seed_ratio, g_cfg.seed_min);
    if (w > 0) n = (size_t)w < sizeof buf ? (size_t)w : sizeof buf - 1;
    for (int i = 0; i < NET_MAX && n + 1 < sizeof buf; i++) {
        const NetStore *s = &g_cfg.net[i];
        if (!s->type) continue;
        w = snprintf(buf + n, sizeof buf - n, "net%d_type=%d\nnet%d_host=%s\nnet%d_path=%s\nnet%d_user=%s\nnet%d_pass=%s\n",
                     i, s->type, i, s->host, i, s->path, i, s->user, i, s->pass);
        if (w <= 0) break;
        if ((size_t)w >= sizeof buf - n) { n = sizeof buf - 1; break; }
        n += (size_t)w;
    }
    fs_write_file(CFG_PATH, buf, n);
}

void cfg_dl_dir(char *out, int sz)
{
    if (g_cfg.dl_dir[0]) { snprintf(out, (size_t)sz, "%s", g_cfg.dl_dir); return; }
    if (g_cfg.dl_root[0]) snprintf(out, (size_t)sz, "%s/ps4hub/downloads", g_cfg.dl_root);
    else snprintf(out, (size_t)sz, "%s", HUB_DOWNLOADS);
}


bool cfg_set_rt_pk(const char *pk)
{
    const char *p = strstr(pk, "pk=");
    if (p) pk = p + 3;
    while (*pk == ' ') pk++;
    size_t n = 0;
    while (pk[n] && pk[n] != '&' && pk[n] != ' ') n++;
    if (n >= sizeof g_cfg.rt_pk) return false;
    for (size_t i = 0; i < n; i++) if (!isalnum((unsigned char)pk[i])) return false;   /* ключ идёт в URL */
    memcpy(g_cfg.rt_pk, pk, n);
    g_cfg.rt_pk[n] = 0;
    return true;
}
