/* test_chart.c: chart geometry and grays (host only). */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "chart.h"
#include "testutil.h"

static widget_t *new_widget(widget_kind kind)
{
    widget_t *w = calloc(1, sizeof *w);
    w->kind = kind;
    for (int s = 0; s < PBM_MAX_SERIES; s++)
        w->series[s].shade = -1;
    for (int i = 0; i < PBM_MAX_SEGMENTS; i++)
        w->segments[i].shade = -1;
    return w;
}

static void set_series(widget_t *w, int s, const char *label, const float *v, int n)
{
    snprintf(w->series[s].label, sizeof w->series[s].label, "%s", label);
    w->series[s].n = n;
    for (int i = 0; i < n; i++)
        w->series[s].v[i] = v[i];
    if (w->n_series < s + 1)
        w->n_series = s + 1;
}

static widget_t *donut(const float *v, int n)
{
    widget_t *w = new_widget(W_DONUT);
    w->n_segments = n;
    for (int i = 0; i < n; i++)
        w->segments[i].value = v[i];
    return w;
}

static void test_shade(void)
{
    static const int pal[] = { 0x000000, 0xAAAAAA, 0x555555, 0xDDDDDD, 0x333333, 0x888888 };
    for (int i = 0; i < 8; i++)
        CHECK_INT(chart_shade(i, -1), pal[i % 6]);
    CHECK_INT(chart_shade(3, 0), 0x000000);
    CHECK_INT(chart_shade(0, 15), 0xFFFFFF);
    CHECK_INT(chart_shade(0, 20), 0xFFFFFF);
    CHECK_INT(chart_shade(2, 7), 0x777777);
    CHECK_INT(chart_shade(1, -1), 0xAAAAAA);
}

static void test_range(void)
{
    float lo, hi;
    const float a[] = { 3, 7, 5 }, b[] = { -2, 4 }, eq[] = { 5, 5 };
    const float pos[] = { 5, 9, 7 }, neg[] = { -3, -1 };

    widget_t *w = new_widget(W_LINE);
    set_series(w, 0, "a", a, 3);
    w->has_min = w->has_max = 1; w->min = 0; w->max = 100;
    chart_range(w, &lo, &hi);
    CHECK(lo == 0 && hi == 100);

    w->has_min = w->has_max = 0;
    set_series(w, 1, "b", b, 2);
    chart_range(w, &lo, &hi);
    CHECK(lo == -2 && hi == 7);

    /* one bound given: the other from the data */
    w->has_max = 1; w->max = 50;
    chart_range(w, &lo, &hi);
    CHECK(lo == -2 && hi == 50);
    free(w);

    w = new_widget(W_LINE);
    set_series(w, 0, "", eq, 2);
    chart_range(w, &lo, &hi);
    CHECK(lo == 4 && hi == 6);
    free(w);

    w = new_widget(W_BAR);
    set_series(w, 0, "", pos, 3);
    chart_range(w, &lo, &hi);
    CHECK(lo == 0 && hi == 9);
    set_series(w, 0, "", neg, 2);
    chart_range(w, &lo, &hi);
    CHECK(lo == -3 && hi == 0);
    free(w);

    w = new_widget(W_LINE);
    chart_range(w, &lo, &hi);
    CHECK(lo == 0 && hi == 1);
    w->has_min = w->has_max = 1; w->min = 10; w->max = 2;
    chart_range(w, &lo, &hi);
    CHECK(lo == 2 && hi == 10);
    free(w);
}

static void test_xy(void)
{
    /* plot y0=100, h=50: hi -> 100, lo -> 149 */
    CHECK_INT(chart_y(0, 0, 10, 100, 50), 149);
    CHECK_INT(chart_y(10, 0, 10, 100, 50), 100);
    CHECK_INT(chart_y(-5, 0, 10, 100, 50), 149);
    CHECK_INT(chart_y(99, 0, 10, 100, 50), 100);
    CHECK_INT(chart_y(5, 0, 10, 100, 51), 125);
    int y = chart_y(3, 0, 10, 0, 1);
    CHECK_INT(y, 0);
    y = chart_y(3, 5, 5, 10, 20);
    CHECK(y >= 10 && y < 30);

    CHECK_INT(chart_x(0, 10, 20, 100), 20);
    CHECK_INT(chart_x(9, 10, 20, 100), 119);
    CHECK_INT(chart_x(0, 1, 20, 100), 70);
    CHECK_INT(chart_x(0, 0, 20, 100), 70);
    for (int i = 1; i < 120; i++)
        CHECK(chart_x(i, 120, 0, 300) > chart_x(i - 1, 120, 0, 300));
}

static void test_bars(void)
{
    const int widths[] = { 30, 300, 722 };
    const int x0 = 17;
    for (unsigned wi = 0; wi < sizeof widths / sizeof widths[0]; wi++) {
        int W = widths[wi];
        for (int ncat = 1; ncat <= 24; ncat++)
            for (int ns = 1; ns <= 3; ns++) {
                int px = -1;   /* right edge of the previous category's bars */
                for (int k = 0; k < ncat; k++) {
                    int gx0 = x0 + k * W / ncat, gx1 = x0 + (k + 1) * W / ncat;
                    int roomy = (gx1 - gx0) - (gx1 - gx0) / 5 >= ns;
                    int prev_end = -1;
                    for (int s = 0; s < ns; s++) {
                        int bx, bw;
                        chart_bar_x(k, s, ncat, ns, x0, W, &bx, &bw);
                        CHECK(bw >= 1);
                        CHECK(bx >= x0 && bx + bw <= x0 + W);
                        CHECK(bx >= gx0 && bx + bw <= gx1);   /* never into a neighbour */
                        CHECK(bx >= px);
                        if (roomy) {
                            CHECK(bx >= prev_end);           /* series side by side */
                            prev_end = bx + bw;
                        }
                    }
                    px = gx1;
                }
            }
    }
    /* a roomy case, exact numbers: w=300, 3 categories, 2 series */
    int bx, bw;
    chart_bar_x(1, 1, 3, 2, 0, 300, &bx, &bw);
    CHECK_INT(bw, 40);
    CHECK_INT(bx, 100 + 10 + 40);
}

static void test_donut(void)
{
    float ends[PBM_MAX_SEGMENTS];
    const float v11[] = { 1, 1 }, v01[] = { 0, 1 }, v112[] = { 1, 1, 2 }, v00[] = { 0, -1 };

    widget_t *w = donut(v11, 2);
    int n = chart_donut_prepare(w, ends);
    CHECK_INT(n, 2);
    CHECK(fabsf(ends[0] - 0.5f) < 1e-6f && ends[1] == 1.0f);
    CHECK_INT(chart_donut_index(10, -10, ends, n), 0);   /* upper right */
    CHECK_INT(chart_donut_index(-10, 10, ends, n), 1);   /* lower left */
    free(w);

    w = donut(v01, 2);
    n = chart_donut_prepare(w, ends);
    CHECK_INT(n, 2);
    for (int dx = -10; dx <= 10; dx += 5)
        for (int dy = -10; dy <= 10; dy += 5)
            CHECK_INT(chart_donut_index(dx, dy, ends, n), 1);
    free(w);

    w = donut(v112, 3);
    n = chart_donut_prepare(w, ends);
    CHECK_INT(n, 3);
    CHECK_INT(chart_donut_index(10, 0, ends, n), 1);    /* 3 o'clock: 0.25 */
    CHECK_INT(chart_donut_index(-5, -10, ends, n), 2);  /* about 11 o'clock */
    CHECK_INT(chart_donut_index(1, -10, ends, n), 0);   /* just past 12 */
    free(w);

    w = donut(v00, 2);
    CHECK_INT(chart_donut_prepare(w, ends), 0);
    free(w);
    w = donut(v00, 0);
    CHECK_INT(chart_donut_prepare(w, ends), 0);
    free(w);
}

static void test_legend(void)
{
    chart_entry e[8];
    const float v[] = { 1, 2 };

    widget_t *w = new_widget(W_LINE);
    set_series(w, 0, "CPU", v, 2);
    set_series(w, 1, "", v, 2);
    set_series(w, 2, "RAM", v, 2);
    w->series[2].shade = 9;
    CHECK_INT(chart_legend(w, e, 8), 0);   /* legend off */
    w->legend = 1;
    int n = chart_legend(w, e, 8);
    CHECK_INT(n, 2);
    CHECK_STR(e[0].label, "CPU");
    CHECK_INT(e[0].color, chart_shade(0, -1));
    CHECK_INT(e[0].index, 0);
    CHECK_STR(e[1].label, "RAM");
    CHECK_INT(e[1].color, chart_shade(2, 9));
    CHECK_INT(e[1].index, 2);
    CHECK_INT(chart_legend(w, e, 1), 1);
    free(w);

    const float sv[] = { 52, 48 };
    w = donut(sv, 2);
    w->legend = 1;
    strcpy(w->segments[0].label, "used");
    strcpy(w->segments[1].label, "free");
    n = chart_legend(w, e, 8);
    CHECK_INT(n, 2);
    CHECK_STR(e[1].label, "free");
    CHECK_INT(e[1].color, chart_shade(1, -1));
    free(w);

    w = new_widget(W_TILE);
    w->legend = 1;
    set_series(w, 0, "x", v, 2);
    CHECK_INT(chart_legend(w, e, 8), 0);
    free(w);
}

static int inside(rect a, int x, int y, int w, int h)
{
    return a.w >= 0 && a.h >= 0 &&
           (a.w == 0 || a.h == 0 ||
            (a.x >= x && a.y >= y && a.x + a.w <= x + w && a.y + a.h <= y + h));
}

static int overlap(rect a, rect b)
{
    if (a.w <= 0 || a.h <= 0 || b.w <= 0 || b.h <= 0)
        return 0;
    return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
}

static int wx_ok(const wx_layout *l, int x, int y, int w, int h)
{
    rect r[6] = { l->icon, l->temp, l->cond, l->facts, l->chart, l->labels };
    for (int i = 0; i < 6; i++) {
        if (!inside(r[i], x, y, w, h))
            return 0;
        if ((r[i].w == 0) != (r[i].h == 0))
            return 0;
        for (int j = i + 1; j < 6; j++)
            if (overlap(r[i], r[j]))
                return 0;
    }
    return l->fact_rows >= 0 && l->fact_cols >= 0;
}

static void test_weather_layout(void)
{
    wx_layout l;
    /* the weather body of a full page cell */
    chart_weather_layout(22, 120, 714, 800, 4, 30, &l);
    CHECK(wx_ok(&l, 22, 120, 714, 800));
    CHECK_INT(l.icon.x, 22);
    CHECK_INT(l.icon.y, 120);
    CHECK_INT(l.icon.w, l.icon.h);
    CHECK(l.icon.w >= 150 && l.icon.w <= WX_ICON_MAX);
    CHECK(l.temp.x > l.icon.x + l.icon.w && l.temp.x + l.temp.w == 22 + 714);
    CHECK_INT(l.cond.y, l.temp.y + l.temp.h);
    CHECK_INT(l.fact_cols, 2);
    CHECK_INT(l.fact_rows, 2);
    CHECK_INT(l.facts.h, 60);
    CHECK(l.facts.y >= l.icon.y + l.icon.h);
    CHECK(l.chart.y > l.facts.y + l.facts.h - 1);
    CHECK(l.chart.h >= 200);
    CHECK_INT(l.labels.y, l.chart.y + l.chart.h);
    CHECK_INT(l.labels.h, 30);
    CHECK_INT(l.labels.y + l.labels.h, 120 + 800);   /* uses the whole height */

    chart_weather_layout(22, 120, 714, 800, 6, 30, &l);
    CHECK(wx_ok(&l, 22, 120, 714, 800));
    CHECK_INT(l.fact_cols, 2);
    CHECK_INT(l.fact_rows, 3);
    CHECK(l.chart.h >= 200);

    chart_weather_layout(22, 120, 714, 800, 3, 30, &l);
    CHECK_INT(l.fact_cols, 1);
    CHECK_INT(l.fact_rows, 3);

    chart_weather_layout(0, 0, 714, 800, 0, 30, &l);
    CHECK(wx_ok(&l, 0, 0, 714, 800));
    CHECK_INT(l.fact_rows, 0);
    CHECK_INT(l.facts.w, 0);
    CHECK_INT(l.chart.y, l.icon.h + WX_GAP);

    /* a 1x1 cell: the facts go first */
    chart_weather_layout(10, 50, 361, 280, 4, 30, &l);
    CHECK(wx_ok(&l, 10, 50, 361, 280));
    CHECK_INT(l.fact_rows, 0);
    CHECK_INT(l.facts.h, 0);
    CHECK(l.chart.h >= WX_MIN_CHART_H);
    CHECK(l.icon.w > 0);

    /* smaller: the chart goes too, the facts come back when they fit */
    chart_weather_layout(10, 50, 361, 200, 4, 30, &l);
    CHECK(wx_ok(&l, 10, 50, 361, 200));
    CHECK_INT(l.chart.h, 0);
    CHECK_INT(l.labels.h, 0);
    CHECK_INT(l.fact_rows, 2);
    chart_weather_layout(10, 50, 361, 120, 6, 30, &l);
    CHECK(wx_ok(&l, 10, 50, 361, 120));
    CHECK_INT(l.chart.h, 0);
    CHECK_INT(l.fact_rows, 0);

    /* every size: never negative, never outside, never overlapping */
    int bad = 0;
    for (int w = 0; w <= 400 && !bad; w += 7)
        for (int h = -10; h <= 900 && !bad; h += 9)
            for (int nf = -1; nf <= 7 && !bad; nf++) {
                chart_weather_layout(5, 5, w, h, nf, nf == 7 ? 0 : 30, &l);
                bad = !wx_ok(&l, 5, 5, w, h) ||
                      (l.chart.h != 0 && l.chart.h < WX_MIN_CHART_H);
                if (bad)
                    fprintf(stderr, "weather layout %dx%d facts=%d\n", w, h, nf);
            }
    CHECK(!bad);

    chart_weather_layout(0, 0, 0, 800, 4, 30, &l);
    wx_layout zero;
    memset(&zero, 0, sizeof zero);
    CHECK(memcmp(&l, &zero, sizeof l) == 0);
}

static void test_now_x(void)
{
    CHECK_INT(chart_now_x(-1, 24, 0, 230), -1);
    CHECK_INT(chart_now_x(24, 24, 0, 230), -1);
    CHECK_INT(chart_now_x(0, 0, 0, 230), -1);
    CHECK_INT(chart_now_x(0, 24, 10, 231), 10);
    CHECK_INT(chart_now_x(23, 24, 10, 231), 240);
    CHECK_INT(chart_now_x(5, 24, 10, 231), chart_x(5, 24, 10, 231));
    CHECK_INT(chart_now_x(0, 1, 10, 100), 60);
}

int main(void)
{
    test_shade();
    test_range();
    test_xy();
    test_bars();
    test_donut();
    test_legend();
    test_weather_layout();
    test_now_x();
    return TEST_DONE("test_chart");
}
