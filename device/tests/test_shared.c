/* test_shared.c: shared_show_page (the UI -> worker page handoff). */
#include "../src/shared.h"
#include "../src/state.h"
#include "testutil.h"

#include <stdio.h>
#include <stdlib.h>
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

static void test_replay(void)
{
    char err[128];
    const char *doc = "{\"pages\":["
                      "{\"id\":\"overview\",\"widgets\":[{\"id\":\"t\"}]},"
                      "{\"id\":\"radar\",\"widgets\":[{\"id\":\"radar\",\"type\":\"map\","
                      "\"src\":\"/api/radar.gray?v=1\",\"width\":734,\"height\":864,"
                      "\"replaySrc\":\"/api/radar/replay.gray?v=ab\"}]}]}";
    dash_state *st = state_parse(doc, strlen(doc), err, sizeof err);
    CHECK(st != NULL);
    if (!st)
        return;
    shared_t sh;
    shared_init(&sh, 1);
    pbm_replay *rp = NULL;
    int busy = -1;

    /* no map / no replay_src: nothing requested */
    CHECK_INT(shared_replay_request(&sh, NULL), -1);
    CHECK_INT(shared_replay_request(&sh, &st->pages[0].widgets[0]), -1);
    CHECK_STR(sh.rep_want, "");
    CHECK_INT(sh.rep_gen, 0);

    shared_show_page(&sh, st, 1);
    const widget_t *mw = state_find_image_on_page(st, 1);
    CHECK(mw != NULL);
    CHECK_INT(shared_replay_request(&sh, mw), 0);
    CHECK_STR(sh.rep_want, "/api/radar/replay.gray?v=ab");
    CHECK_INT(sh.rep_w, 734);
    CHECK_INT(sh.rep_h, 864);
    CHECK_INT(sh.rep_gen, 1);
    CHECK_INT(shared_replay_take(&sh, &rp, err, sizeof err, &busy), 0);
    CHECK(rp == NULL);
    CHECK_INT(busy, 0);

    /* the same page again (a new state taken) keeps the request */
    CHECK_INT(shared_show_page(&sh, st, 1), 0);
    CHECK_STR(sh.rep_want, "/api/radar/replay.gray?v=ab");

    /* a strip handed over (as the worker does): taken, request done */
    pbm_replay *got = calloc(1, sizeof *got);
    snprintf(got->src, sizeof got->src, "%s", sh.rep_want);
    got->n = 2;
    sh.rep_pending = got;
    CHECK_INT(shared_replay_take(&sh, &rp, err, sizeof err, NULL), 1);
    CHECK(rp == got);
    CHECK(sh.rep_pending == NULL);
    CHECK_STR(sh.rep_want, "");
    replay_free(rp);

    /* an error: copied once, then cleared */
    CHECK_INT(shared_replay_request(&sh, mw), 0);
    CHECK_INT(sh.rep_gen, 2);
    snprintf(sh.rep_err, sizeof sh.rep_err, "HTTP 503");
    sh.rep_want[0] = '\0';
    CHECK_INT(shared_replay_take(&sh, &rp, err, sizeof err, NULL), -1);
    CHECK_STR(err, "HTTP 503");
    CHECK_STR(sh.rep_err, "");
    CHECK_INT(shared_replay_take(&sh, &rp, err, sizeof err, NULL), 0);

    /* cancel: request, untaken strip and error dropped */
    CHECK_INT(shared_replay_request(&sh, mw), 0);
    sh.rep_pending = calloc(1, sizeof *sh.rep_pending);
    snprintf(sh.rep_err, sizeof sh.rep_err, "x");
    shared_replay_cancel(&sh);
    CHECK_STR(sh.rep_want, "");
    CHECK_STR(sh.rep_err, "");
    CHECK(sh.rep_pending == NULL);

    /* another page clears the request and an untaken strip */
    CHECK_INT(shared_replay_request(&sh, mw), 0);
    sh.rep_pending = calloc(1, sizeof *sh.rep_pending);
    CHECK_INT(shared_show_page(&sh, st, 0), 1);
    CHECK_STR(sh.rep_want, "");
    CHECK(sh.rep_pending == NULL);
    CHECK_INT(sh.rep_w, 0);

    /* an untaken strip is freed by shared_destroy (ASan checks) */
    sh.rep_pending = calloc(1, sizeof *sh.rep_pending);
    shared_destroy(&sh);
    state_free(st);
}

int main(void)
{
    test_show_page();
    test_replay();
    return TEST_DONE("test_shared");
}
