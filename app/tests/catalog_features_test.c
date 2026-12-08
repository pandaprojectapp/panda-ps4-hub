#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "app.h"
#include "catalog/catalog.h"
#include "catalog/genres.h"
#include "net/http.h"
#include "screens.h"
#include "sys/fs.h"
#include "sys/log.h"
#include "sys/wishlist.h"

/* Минимальные заглушки подсистем ввода-вывода и сети для хостовых тестов. */
int http_get_mem(const char *url, char **out, size_t *out_len, size_t max_bytes)
{
    (void)url; (void)out; (void)out_len; (void)max_bytes;
    return -1;
}

int http_post_mem(const char *url, const char *body, char **out, size_t *out_len, size_t max_bytes)
{
    (void)url; (void)body; (void)out; (void)out_len; (void)max_bytes;
    return -1;
}

void log_printf(const char *fmt, ...)
{
    (void)fmt;
}

char *fs_read_file(const char *path, size_t *out_len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return NULL; }
    rewind(f);
    char *buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t got = sz > 0 ? fread(buf, 1, (size_t)sz, f) : 0;
    fclose(f);
    buf[got] = '\0';
    if (out_len) *out_len = got;
    return buf;
}

bool fs_write_file(const char *path, const void *data, size_t len)
{
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    size_t put = len > 0 ? fwrite(data, 1, len, f) : 0;
    fclose(f);
    return put == len;
}

static void test_wishlist(void)
{
    char path[128];
    snprintf(path, sizeof path, "/tmp/ps4hub_wish_test_%d.txt", (int)getpid());
    unlink(path);

    wishlist_load_file(path);
    assert(wishlist_count() == 0);

    CatalogItem a = { .title = "[PS4] Game\tOne\n", .slug = "/ps4/game-1", .cover_url = "/img/1.jpg", .cusa = "CUSA00001", .size_text = "10 GB", .id = 101 };
    CatalogItem b = { .title = "[PS4] Game Two",    .slug = "/ps4/game-2", .cover_url = "https://cdn.example/2.jpg", .cusa = "CUSA00002", .size_text = "20 GB", .id = 102 };
    CatalogItem c = { .title = "[PS4] Game Three",  .slug = "/ps4/game-3", .cover_url = NULL, .cusa = "CUSA00003", .size_text = "30 GB", .id = 103 };

    assert(wishlist_toggle(&a) == true);
    assert(wishlist_toggle(&b) == true);
    assert(wishlist_toggle(&c) == true);
    assert(wishlist_count() == 3);
    /* Новейшие сверху */
    assert(wishlist_get(0)->id == 103);
    assert(wishlist_get(1)->id == 102);
    assert(wishlist_get(2)->id == 101);
    assert(wishlist_has(&a));
    assert(wishlist_has(&b));

    /* Совпадение по id при отличающемся slug */
    CatalogItem same_id = { .title = "Alias", .slug = "/other/slug", .id = 102 };
    assert(wishlist_has(&same_id));

    /* Сохранение и повторное чтение с санитизацией табов/переводов строк */
    wishlist_load_file(path);
    assert(wishlist_count() == 3);
    assert(wishlist_get(2)->id == 101);
    assert(strchr(wishlist_get(2)->title, '\t') == NULL);
    assert(strchr(wishlist_get(2)->title, '\n') == NULL);

    /* Удаление через toggle */
    assert(wishlist_toggle(&b) == false);
    assert(wishlist_count() == 2);
    assert(!wishlist_has(&b));

    wishlist_load_file(path);
    assert(wishlist_count() == 2);
    assert(wishlist_get(0)->id == 103);
    assert(wishlist_get(1)->id == 101);

    /* Удаление по индексу и очистка */
    wishlist_remove_at(0);
    assert(wishlist_count() == 1);
    assert(wishlist_get(0)->id == 101);
    wishlist_clear();
    assert(wishlist_count() == 0);

    /* Проверка лимита WISHLIST_MAX */
    for (int i = 1; i <= WISHLIST_MAX + 5; i++) {
        char slug[64], title[64];
        snprintf(slug, sizeof slug, "/ps4/cap-%d", i);
        snprintf(title, sizeof title, "Cap Game %d", i);
        CatalogItem it = { .title = title, .slug = slug, .id = 1000 + i };
        assert(wishlist_toggle(&it) == true);
    }
    assert(wishlist_count() == WISHLIST_MAX);
    assert(wishlist_get(0)->id == 1000 + WISHLIST_MAX + 5);

    wishlist_clear();
    unlink(path);
}

static void test_genres_and_categories(const char *real_tsv)
{
    assert(cat_count() == 17);
    for (int i = 0; i < 5; i++) assert(cat_get(i)->is_live == true);
    for (int i = 5; i < 17; i++) {
        assert(cat_get(i)->is_live == false);
        assert(cat_get(i)->mask != 0);
    }

    char tsv[128];
    snprintf(tsv, sizeof tsv, "/tmp/ps4hub_genres_test_%d.tsv", (int)getpid());
    const char *sample =
        "# header\n"
        "003\t10\tCUSA10001\t10 GB\t/_ld/1/1.jpg\t/ps4/g1\t[PS4] Action Rus (CUSA10001)\n"
        "008\t20\tCUSA10002\t20 GB\thttps://cdn/2.jpg\t/ps4/g2\t[PS4] RPG Only (CUSA10002)\n"
        "00a\t30\tCUSA10003\t30 GB\t/_ld/3/3.jpg\t/ps4/g3\t[PS4] Action RPG (CUSA10003)\n"
        "401\t40\tCUSA10004\t5 GB\t/_ld/4/4.jpg\t/ps4/g4\t[PS4] Sport Rus (CUSA10004)\n";
    assert(fs_write_file(tsv, sample, strlen(sample)));

    genres_load_file(tsv);
    assert(genres_total() == 4);
    assert(genres_count(GENRE_RUS) == 2);
    assert(genres_count(GENRE_ACTION) == 2);
    assert(genres_count(GENRE_RPG) == 2);
    assert(genres_count(GENRE_SPORTSIM) == 1);
    assert(genres_count(GENRE_HORROR) == 0);

    /* Пагинация per_page = 1 по GENRE_ACTION (2 игры -> 2 страницы) */
    Catalog *p1 = genres_page(GENRE_ACTION, 0, 1);
    assert(p1 && p1->page == 1 && p1->total_pages == 2 && p1->total_items == 2 && p1->has_next == true && p1->count == 1);
    assert(strcmp(p1->items[0].cover_url, CATALOG_BASE "/_ld/1/1.jpg") == 0);
    catalog_free(p1);

    Catalog *p2 = genres_page(GENRE_ACTION, 99, 1);
    assert(p2 && p2->page == 2 && p2->total_pages == 2 && p2->has_next == false && p2->count == 1);
    assert(p2->items[0].id == 30);
    catalog_free(p2);

    Catalog *p_rpg = genres_page(GENRE_RPG, 1, 15);
    assert(p_rpg && p_rpg->count == 2);
    assert(strcmp(p_rpg->items[0].cover_url, "https://cdn/2.jpg") == 0);
    catalog_free(p_rpg);

    /* Проверка реального сгенерированного индекса app/assets/genres.tsv */
    if (real_tsv && real_tsv[0]) {
        genres_load_file(real_tsv);
        assert(genres_total() > 100);
        for (int i = 5; i < cat_count(); i++) {
            int cnt = genres_count(cat_get(i)->mask);
            assert(cnt > 0);
        }
        Catalog *rus1 = genres_page(GENRE_RUS, 1, 15);
        assert(rus1 && rus1->count == 15 && rus1->total_pages >= 2);
        catalog_free(rus1);
    }

    genres_free();
    unlink(tsv);
}

static void test_pagination_parser(void)
{
    assert(lg_parse_total_pages(NULL, 1) == 1);
    assert(lg_parse_total_pages("<div id=\"entryID99999\">Game 50000</div>", 3) == 3);

    const char *p1_html =
        "<div id=\"entryID22719\">9999</div>"
        "<div style=\"text-align:center;\"><span class=\"pagesBlockuz1\">"
        "<b class=\"swchItemA\"><span>1</span></b> "
        "<a class=\"swchItem\" href=\"/load/.../42-2-10\"><span>2</span></a> "
        "<a class=\"swchItem\" href=\"/load/.../42-3-10\"><span>3</span></a> "
        "<span class=\"swchItemDots\"><span>...</span></span> "
        "<a class=\"swchItem\" href=\"/load/.../42-175-10\"><span>175</span></a> "
        "<a class=\"swchItem swchItem-next\" href=\"/load/.../42-2-10\"><span>&raquo;</span></a>"
        "</span></div>";
    assert(lg_parse_total_pages(p1_html, 1) == 175);

    const char *last_html =
        "<span class=\"pagesBlockuz1\">"
        "<a class=\"swchItem\" href=\"/42-1\"><span>&laquo;</span></a> "
        "<a class=\"swchItem\" href=\"/42-1\"><span>1</span></a> "
        "<a class=\"swchItem\" href=\"/42-9\"><span>9</span></a> "
        "<b class=\"swchItemA\"><span> 10 </span></b>"
        "</span></div><div id=\"after\">99999</div>";
    assert(lg_parse_total_pages(last_html, 10) == 10);
}

int main(int argc, char **argv)
{
    test_wishlist();
    test_genres_and_categories(argc > 1 ? argv[1] : NULL);
    test_pagination_parser();
    printf("catalog features ok\n");
    return 0;
}
