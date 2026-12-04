/* uipolicy.c: pure decisions of the UI thread. No InkView. */
#include "uipolicy.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PBM_DEEP_MAX_SEC 86400.0   /* a period is at most a day */

int ui_batt_redraw_due(int shown_pct, int shown_chg, int pct, int chg)
{
    if ((shown_chg != 0) != (chg != 0))
        return 1;
    if ((shown_pct < 0) != (pct < 0))
        return 1;
    if (pct < 0)
        return 0;
    return abs(pct - shown_pct) >= UI_BATT_STEP;
}

int ui_tick_ms(double now, double fast_until)
{
    return now < fast_until ? UI_TICK_FAST_MS : UI_TICK_IDLE_MS;
}

void ui_period_label(int sec, char *buf, size_t n)
{
    if (sec >= 3600 && sec % 3600 == 0)
        snprintf(buf, n, "%dh", sec / 3600);
    else if (sec >= 60 && sec % 60 == 0)
        snprintf(buf, n, "%dm", sec / 60);
    else
        snprintf(buf, n, "%ds", sec);
}

int ui_page_content_changed(const page_t *a, const page_t *b)
{
    if (strcmp(a->title, b->title) != 0 || a->cols != b->cols || a->rows != b->rows ||
        a->n_widgets != b->n_widgets || a->n_widgets_total != b->n_widgets_total)
        return 1;
    for (int i = 0; i < a->n_widgets; i++)
        if (!widget_equal(&a->widgets[i], &b->widgets[i]))
            return 1;
    return 0;
}

void ui_page_times(const dash_state *old, const time_t *old_t, const dash_state *nw,
                   time_t *new_t, time_t now)
{
    for (int i = 0; i < nw->n_pages; i++) {
        new_t[i] = now;
        int j = old ? state_find_page(old, nw->pages[i].id) : -1;
        if (j >= 0 && old_t[j] && !ui_page_content_changed(&old->pages[j], &nw->pages[i]))
            new_t[i] = old_t[j];
    }
}

int ui_deep_idle_ms(const ui_deep_in *in, const char **why)
{
    const char *w = "";
    double sleep = in->due - UI_DEEP_LEAD_SEC - in->now;
    if (!in->enabled)
        w = "off";
    else if (in->period < in->min_period)
        w = "short period";
    else if (in->ui_busy)
        w = "ui busy";
    else if (!in->worker_waiting || in->due <= 0)
        w = "worker busy";
    else if (in->img_busy)
        w = "image busy";
    else if (in->since_render < UI_DEEP_SETTLE_SEC)
        w = "screen settling";
    else if (sleep < UI_DEEP_MIN_SLEEP_SEC)
        w = "due soon";
    if (why)
        *why = w;
    if (*w)
        return 0;
    if (sleep > PBM_DEEP_MAX_SEC)
        sleep = PBM_DEEP_MAX_SEC;
    return (int)(sleep * 1000.0);
}

int ui_deep_reconnect_done(int *fails, int ok)
{
    if (ok) {
        *fails = 0;
        return 0;
    }
    return ++*fails >= UI_DEEP_MAX_FAILS;
}

conn_state ui_conn_shown(conn_state worker, conn_state shown, int *hide)
{
    if (*hide && worker == CONN_WAIT_NET)
        return shown;
    *hide = 0;
    return worker;
}

int ui_heartbeat_due(double now, double *last)
{
    if (now - *last < UI_HEARTBEAT_SEC)
        return 0;
    *last = now;
    return 1;
}
