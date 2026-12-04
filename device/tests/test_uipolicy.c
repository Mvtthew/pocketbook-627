/* test_uipolicy.c: the pure UI decisions (battery step, tick period, period
 * label, per-page "Updated" time, deep idle). */
#include "../src/uipolicy.h"
#include "testutil.h"

#include <string.h>

static dash_state *parse(const char *json)
{
    char err[128];
    dash_state *s = state_parse(json, strlen(json), err, sizeof err);
    CHECK(s != NULL);
    return s;
}

static void test_batt(void)
{
    CHECK_INT(ui_batt_redraw_due(87, 0, 87, 0), 0);
    CHECK_INT(ui_batt_redraw_due(87, 0, 86, 0), 0);
    CHECK_INT(ui_batt_redraw_due(87, 0, 83, 0), 0);
    CHECK_INT(ui_batt_redraw_due(87, 0, 82, 0), 1);
    CHECK_INT(ui_batt_redraw_due(80, 0, 85, 0), 1);   /* up too */
    CHECK_INT(ui_batt_redraw_due(87, 0, 87, 1), 1);   /* charger plugged */
    CHECK_INT(ui_batt_redraw_due(87, 1, 87, 0), 1);
    CHECK_INT(ui_batt_redraw_due(-1, 0, 87, 0), 1);   /* became known */
    CHECK_INT(ui_batt_redraw_due(87, 0, -1, 0), 1);
    CHECK_INT(ui_batt_redraw_due(-1, 0, -1, 0), 0);
    /* flapping at a value does not redraw */
    CHECK_INT(ui_batt_redraw_due(85, 0, 84, 0), 0);
}

static void test_tick(void)
{
    CHECK_INT(ui_tick_ms(100.0, 0.0), UI_TICK_IDLE_MS);
    CHECK_INT(ui_tick_ms(100.0, 105.0), UI_TICK_FAST_MS);
    CHECK_INT(ui_tick_ms(105.0, 105.0), UI_TICK_IDLE_MS);
}

static void test_label(void)
{
    char b[16];
    ui_period_label(30, b, sizeof b);    CHECK_STR(b, "30s");
    ui_period_label(60, b, sizeof b);    CHECK_STR(b, "1m");
    ui_period_label(90, b, sizeof b);    CHECK_STR(b, "90s");
    ui_period_label(300, b, sizeof b);   CHECK_STR(b, "5m");
    ui_period_label(900, b, sizeof b);   CHECK_STR(b, "15m");
    ui_period_label(3600, b, sizeof b);  CHECK_STR(b, "1h");
    ui_period_label(5400, b, sizeof b);  CHECK_STR(b, "90m");
    ui_period_label(86400, b, sizeof b); CHECK_STR(b, "24h");
}

static void test_page_times(void)
{
    dash_state *a = parse("{\"version\":1,\"pages\":["
                          "{\"id\":\"o\",\"widgets\":[{\"id\":\"cpu\",\"value\":\"1\"}]},"
                          "{\"id\":\"w\",\"refreshSec\":900,\"widgets\":[{\"id\":\"t\",\"value\":\"5\"}]}]}");
    /* o changed, w only got another refreshSec and version, x is new */
    dash_state *b = parse("{\"version\":2,\"pages\":["
                          "{\"id\":\"o\",\"widgets\":[{\"id\":\"cpu\",\"value\":\"2\"}]},"
                          "{\"id\":\"x\",\"widgets\":[]},"
                          "{\"id\":\"w\",\"refreshSec\":600,\"widgets\":[{\"id\":\"t\",\"value\":\"5\"}]}]}");
    /* the same as b, w's title changed */
    dash_state *c = parse("{\"version\":3,\"pages\":["
                          "{\"id\":\"o\",\"widgets\":[{\"id\":\"cpu\",\"value\":\"2\"}]},"
                          "{\"id\":\"x\",\"widgets\":[]},"
                          "{\"id\":\"w\",\"title\":\"W\",\"refreshSec\":600,"
                          "\"widgets\":[{\"id\":\"t\",\"value\":\"5\"}]}]}");
    if (!a || !b || !c)
        goto out;
    time_t ta[PBM_MAX_PAGES], tb[PBM_MAX_PAGES], tc[PBM_MAX_PAGES];

    ui_page_times(NULL, NULL, a, ta, 100);
    CHECK_INT(ta[0], 100);
    CHECK_INT(ta[1], 100);

    CHECK_INT(ui_page_content_changed(&a->pages[1], &b->pages[2]), 0);
    CHECK_INT(ui_page_content_changed(&a->pages[0], &b->pages[0]), 1);
    ui_page_times(a, ta, b, tb, 200);
    CHECK_INT(tb[0], 200);   /* o changed */
    CHECK_INT(tb[1], 200);   /* x is new */
    CHECK_INT(tb[2], 100);   /* w kept its time (moved index) */

    ui_page_times(b, tb, c, tc, 300);
    CHECK_INT(tc[0], 200);
    CHECK_INT(tc[1], 200);
    CHECK_INT(tc[2], 300);   /* title is content */

    /* a page time of 0 (never set) becomes now */
    tb[0] = 0;
    ui_page_times(b, tb, b, tc, 400);
    CHECK_INT(tc[0], 400);
    CHECK_INT(tc[2], 100);
out:
    state_free(a);
    state_free(b);
    state_free(c);
}

static ui_deep_in deep_ok(void)
{
    ui_deep_in d;
    memset(&d, 0, sizeof d);
    d.enabled = 1;
    d.period = 900;
    d.min_period = 300;
    d.worker_waiting = 1;
    d.now = 1000.0;
    d.due = 1000.0 + 900.0;
    d.since_render = 60.0;
    return d;
}

static void test_deep_idle(void)
{
    const char *why = "x";
    ui_deep_in d = deep_ok();
    /* wake UI_DEEP_LEAD_SEC before the due time */
    CHECK_INT(ui_deep_idle_ms(&d, &why), (int)((900.0 - UI_DEEP_LEAD_SEC) * 1000));
    CHECK_STR(why, "");
    CHECK(ui_deep_idle_ms(&d, NULL) > 0);

    d = deep_ok(); d.enabled = 0;
    CHECK_INT(ui_deep_idle_ms(&d, &why), 0);
    CHECK_STR(why, "off");
    d = deep_ok(); d.period = 60;          /* overview: stays awake */
    CHECK_INT(ui_deep_idle_ms(&d, &why), 0);
    CHECK_STR(why, "short period");
    d = deep_ok(); d.period = 300;         /* period == min: allowed */
    d.due = d.now + 300;
    CHECK_INT(ui_deep_idle_ms(&d, &why), (int)((300.0 - UI_DEEP_LEAD_SEC) * 1000));
    d = deep_ok(); d.ui_busy = 1;
    CHECK_INT(ui_deep_idle_ms(&d, &why), 0);
    CHECK_STR(why, "ui busy");
    d = deep_ok(); d.worker_waiting = 0;   /* fetching, backoff or WAIT_NET */
    CHECK_INT(ui_deep_idle_ms(&d, &why), 0);
    CHECK_STR(why, "worker busy");
    d = deep_ok(); d.due = 0;              /* never fetched */
    CHECK_INT(ui_deep_idle_ms(&d, &why), 0);
    CHECK_STR(why, "worker busy");
    d = deep_ok(); d.img_busy = 1;
    CHECK_INT(ui_deep_idle_ms(&d, &why), 0);
    CHECK_STR(why, "image busy");
    d = deep_ok(); d.since_render = 1.0;
    CHECK_INT(ui_deep_idle_ms(&d, &why), 0);
    CHECK_STR(why, "screen settling");

    /* just woken (due - lead) after the reconnect: too close to sleep again */
    d = deep_ok(); d.due = d.now + UI_DEEP_LEAD_SEC - 6.0;
    CHECK_INT(ui_deep_idle_ms(&d, &why), 0);
    CHECK_STR(why, "due soon");
    d = deep_ok(); d.due = d.now + UI_DEEP_LEAD_SEC + UI_DEEP_MIN_SLEEP_SEC - 0.5;
    CHECK_INT(ui_deep_idle_ms(&d, &why), 0);
    d = deep_ok(); d.due = d.now + UI_DEEP_LEAD_SEC + UI_DEEP_MIN_SLEEP_SEC;
    CHECK_INT(ui_deep_idle_ms(&d, &why), (int)(UI_DEEP_MIN_SLEEP_SEC * 1000));
    /* overdue (woken late): no sleep */
    d = deep_ok(); d.due = d.now - 5;
    CHECK_INT(ui_deep_idle_ms(&d, &why), 0);
    /* a day at most */
    d = deep_ok(); d.period = 86400; d.due = d.now + 200000;
    CHECK_INT(ui_deep_idle_ms(&d, &why), 86400 * 1000);
}

static void test_deep_fails(void)
{
    int f = 0;
    CHECK_INT(ui_deep_reconnect_done(&f, 0), 0);
    CHECK_INT(f, 1);
    CHECK_INT(ui_deep_reconnect_done(&f, 1), 0);   /* an ok resets */
    CHECK_INT(f, 0);
    CHECK_INT(ui_deep_reconnect_done(&f, 0), 0);
    CHECK_INT(ui_deep_reconnect_done(&f, 0), 1);   /* two in a row */
    CHECK_INT(f, UI_DEEP_MAX_FAILS);
}

static void test_conn_shown(void)
{
    int hide = 1;
    /* deep-idle wake: WAIT_NET is hidden, LIVE stays on the screen */
    CHECK_INT(ui_conn_shown(CONN_WAIT_NET, CONN_LIVE, &hide), CONN_LIVE);
    CHECK_INT(hide, 1);
    CHECK_INT(ui_conn_shown(CONN_WAIT_NET, CONN_LIVE, &hide), CONN_LIVE);
    /* the worker moves on: shown, and the hiding ends */
    CHECK_INT(ui_conn_shown(CONN_LIVE, CONN_LIVE, &hide), CONN_LIVE);
    CHECK_INT(hide, 0);
    CHECK_INT(ui_conn_shown(CONN_WAIT_NET, CONN_LIVE, &hide), CONN_WAIT_NET);
    hide = 1;
    CHECK_INT(ui_conn_shown(CONN_RETRY, CONN_LIVE, &hide), CONN_RETRY);
    CHECK_INT(hide, 0);
    hide = 0;
    CHECK_INT(ui_conn_shown(CONN_WAIT_NET, CONN_LIVE, &hide), CONN_WAIT_NET);
}

static void test_heartbeat(void)
{
    double last = 100.0;
    CHECK_INT(ui_heartbeat_due(100.0, &last), 0);
    CHECK_INT(ui_heartbeat_due(100.0 + UI_HEARTBEAT_SEC - 0.5, &last), 0);
    CHECK_INT(ui_heartbeat_due(100.0 + UI_HEARTBEAT_SEC, &last), 1);
    CHECK(last == 100.0 + UI_HEARTBEAT_SEC);
    CHECK_INT(ui_heartbeat_due(last + 1.0, &last), 0);
    /* a long deep idle: one line on the wake, not one per missed period */
    CHECK_INT(ui_heartbeat_due(last + 5 * UI_HEARTBEAT_SEC, &last), 1);
    CHECK_INT(ui_heartbeat_due(last + 1.0, &last), 0);
}

int main(void)
{
    test_deep_idle();
    test_deep_fails();
    test_conn_shown();
    test_heartbeat();
    test_batt();
    test_tick();
    test_label();
    test_page_times();
    return TEST_DONE("test_uipolicy");
}
