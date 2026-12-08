#pragma once
#include <stdbool.h>

#define NET_MAX 4

/* Сетевое хранилище; в путях vfs — «netN:/папка/файл». */
typedef struct {
    int  type;            /* 0 — нет, 1 — SMB, 2 — NFS */
    char host[64];
    char path[128];       /* SMB: шара[/папка], NFS: /экспорт */
    char user[64];        /* SMB; "" — гость */
    char pass[64];        /* SMB; хранится открытым текстом в config.txt, в журнал не пишем */
} NetStore;

typedef struct {
    char dl_root[32];     /* "" — память консоли, иначе "/mnt/usbN" */
    bool keep_pkg;        /* оставлять скачанные PKG после установки */
    bool manual_inst;     /* только скачивать: ставить из «Загрузок» по ✕ */
    bool debug;           /* пускать к порту 8787 с других устройств сети (кнопки, скриншоты, файлы) */
    char rt_pk[48];       /* passkey rutracker для анонса bt*.t-ru.org; "" — анонимно (?magnet) */
    /* торрент-клиент */
    int  bt_down;         /* лимит приёма, КБ/с; 0 — без ограничений */
    int  bt_up;           /* лимит отдачи, КБ/с; 0 — без ограничений, -1 — не раздавать */
    int  bt_conns;        /* одновременных соединений с пирами */
    bool bt_dht, bt_pex, bt_utp, bt_upnp;
    int  dl_max;          /* сколько загрузок качается одновременно, остальные ждут в очереди */
    int  seed_ratio;      /* раздавать после загрузки до рейтинга, в десятых: 0 — не раздавать, -1 — без предела */
    int  seed_min;        /* и не дольше, минут; 0 — без предела */
    char dl_dir[192];     /* папка загрузок, выбранная в «Файлах» (путь vfs); "" — по dl_root */
    NetStore net[NET_MAX];
} Config;

extern Config g_cfg;

void cfg_load(void);
void cfg_save(void);
/* Каталог загрузок по текущим настройкам. */
void cfg_dl_dir(char *out, int sz);
/* Ставит passkey (можно вставить весь URL трекера — берётся часть после «pk=»); "" — убрать. false — неверный ключ. */
bool cfg_set_rt_pk(const char *pk);
