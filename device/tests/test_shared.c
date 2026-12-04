/* test_shared.c: shared_show_page (the UI -> worker page handoff). */
#include "../src/shared.h"
#include "../src/state.h"
#include "testutil.h"

#include <string.h>

static void test_show_page(void)
{
    char err[128];
    const char *doc = "{\"pages\":["
                      "{\"id\":\"overview\",\"widgets\":[{\"id\":\"t\"}]},"
                      "{\"id\":\"map\",\"widgets\":[{\"id\":\"m\",\"type\":\"map\","
                      "\"src\":\"/api/map.gray?v=1\",\"width\":734,\"height\":864}]}]}";
    dash_state *st = state_parse(doc, strlen(doc), err, sizeof err);
    CHECK(st != NULL);
    if (!st)
        return;
    shared_t sh;
    shared_init(&sh, 1);
    CHECK_STR(sh.shown_page, "");
    CHECK_INT(sh.page_gen, 0);

    /* first page: no map */
    CHECK_INT(shared_show_page(&sh, st, 0), 1);
    CHECK_STR(sh.shown_page, "overview");
    CHECK_INT(sh.page_gen, 1);
    CHECK_STR(sh.img_want, "");

    /* the same page again (a new state taken): no page_gen bump */
    CHECK_INT(shared_show_page(&sh, st, 0), 0);
    CHECK_INT(sh.page_gen, 1);

    /* map page: img_want from that page */
    CHECK_INT(shared_show_page(&sh, st, 1), 1);
    CHECK_STR(sh.shown_page, "map");
    CHECK_INT(sh.page_gen, 2);
    CHECK_STR(sh.img_want, "/api/map.gray?v=1");
    CHECK_INT(sh.img_want_w, 734);
    CHECK_INT(sh.img_want_h, 864);
    CHECK_STR(sh.img_want_owner, "map/m");

    /* back: no image wanted any more */
    CHECK_INT(shared_show_page(&sh, st, 0), 1);
    CHECK_STR(sh.img_want, "");
    CHECK_INT(sh.img_want_w, 0);
    CHECK_STR(sh.img_want_owner, "");
    CHECK_INT(sh.page_gen, 3);

    /* out of range / no state: cleared */
    CHECK_INT(shared_show_page(&sh, st, 5), 1);
    CHECK_STR(sh.shown_page, "");
    CHECK_INT(shared_show_page(&sh, NULL, 0), 0);
    CHECK_STR(sh.shown_page, "");
    CHECK_INT(sh.page_gen, 4);

    shared_destroy(&sh);
    state_free(st);
}

int main(void)
{
    test_show_page();
    return TEST_DONE("test_shared");
}
