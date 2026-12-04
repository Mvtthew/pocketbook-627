/* chart.c: see chart.h. */
#include "chart.h"

#include <math.h>
#include <string.h>

#define CHART_TWO_PI 6.28318530717958647692f

static const int palette[CHART_N_PALETTE] = {
    0x000000, 0xAAAAAA, 0x555555, 0xDDDDDD, 0x333333, 0x888888
};

int chart_shade(int index, int shade)
{
    if (shade >= 0) {
        if (shade > 15) shade = 15;
        return shade * 0x111111;
    }
    if (index < 0) index = 0;
    return palette[index % CHART_N_PALETTE];
}

void chart_range(const widget_t *w, float *lo, float *hi)
{
    float l = 0.0f, h = 0.0f;
    int have = 0;
    for (int s = 0; s < w->n_series && s < PBM_MAX_SERIES; s++) {
        const series_t *se = &w->series[s];
        for (int i = 0; i < se->n && i < PBM_MAX_POINTS; i++) {
            float v = se->v[i];
            if (!have) { l = h = v; have = 1; }
            else { if (v < l) l = v; if (v > h) h = v; }
        }
    }
    if (!have && !w->has_min && !w->has_max) {
        *lo = 0.0f; *hi = 1.0f;
        return;
    }
    if (!have) {
        /* only one bound given: the other one follows it */
        l = h = w->has_min ? w->min : w->max;
    }
    if (w->kind == W_BAR) {
        if (l > 0.0f) l = 0.0f;
        if (h < 0.0f) h = 0.0f;
    }
    if (w->has_min) l = w->min;
    if (w->has_max) h = w->max;
    if (l > h) { float t = l; l = h; h = t; }
    if (l == h) { l -= 1.0f; h += 1.0f; }
    *lo = l; *hi = h;
}

int chart_x(int i, int n, int x0, int w)
{
    if (n <= 1)
        return x0 + w / 2;
    if (w <= 1)
        return x0;
    return x0 + (int)((float)i * (float)(w - 1) / (float)(n - 1) + 0.5f);
}

int chart_y(float v, float lo, float hi, int y0, int h)
{
    if (h <= 1)
        return y0;
    if (hi == lo)
        return y0 + (h - 1) / 2;
    float f = (v - lo) / (hi - lo);
    if (!(f >= 0.0f)) f = 0.0f;   /* also NaN */
    if (f > 1.0f) f = 1.0f;
    return y0 + (h - 1) - (int)(f * (float)(h - 1) + 0.5f);
}

void chart_bar_x(int k, int s, int ncat, int nseries, int x0, int w, int *bx, int *bw)
{
    if (ncat < 1) ncat = 1;
    if (nseries < 1) nseries = 1;
    int gx0 = x0 + k * w / ncat;
    int gx1 = x0 + (k + 1) * w / ncat;
    int gw = gx1 - gx0;
    int gap = gw / 5;
    int b = (gw - gap) / nseries;
    if (b < 1) b = 1;
    int x = gx0 + gap / 2 + s * b;
    if (x + b > gx1) {
        /* too narrow for every series: squeeze into the category */
        x = gx1 - b;
        if (x < gx0) { x = gx0; b = gw > 0 ? gw : 1; }
    }
    *bx = x;
    *bw = b;
}

int chart_donut_prepare(const widget_t *w, float ends[PBM_MAX_SEGMENTS])
{
    int n = w->n_segments;
    if (n > PBM_MAX_SEGMENTS) n = PBM_MAX_SEGMENTS;
    float sum = 0.0f;
    for (int i = 0; i < n; i++)
        if (w->segments[i].value > 0.0f)
            sum += w->segments[i].value;
    if (n <= 0 || !(sum > 0.0f))
        return 0;
    float acc = 0.0f;
    for (int i = 0; i < n; i++) {
        if (w->segments[i].value > 0.0f)
            acc += w->segments[i].value;
        ends[i] = acc / sum;
    }
    ends[n - 1] = 1.0f;
    return n;
}

int chart_donut_index(int dx, int dy, const float *ends, int n)
{
    if (n <= 0)
        return 0;
    float a = atan2f((float)dx, (float)-dy);
    if (a < 0.0f) a += CHART_TWO_PI;
    float f = a / CHART_TWO_PI;
    for (int i = 0; i < n; i++)
        if (f < ends[i])
            return i;
    return n - 1;
}

int chart_legend(const widget_t *w, chart_entry *out, int max)
{
    if (!w->legend || !out || max <= 0)
        return 0;
    int k = 0;
    if (w->kind == W_LINE || w->kind == W_BAR) {
        for (int s = 0; s < w->n_series && s < PBM_MAX_SERIES && k < max; s++) {
            const series_t *se = &w->series[s];
            if (!se->label[0]) continue;
            out[k].label = se->label;
            out[k].color = chart_shade(s, se->shade);
            out[k].index = s;
            k++;
        }
    } else if (w->kind == W_DONUT) {
        for (int i = 0; i < w->n_segments && i < PBM_MAX_SEGMENTS && k < max; i++) {
            const segment_t *sg = &w->segments[i];
            if (!sg->label[0]) continue;
            out[k].label = sg->label;
            out[k].color = chart_shade(i, sg->shade);
            out[k].index = i;
            k++;
        }
    }
    return k;
}

static rect mk_rect(int x, int y, int w, int h)
{
    rect r = { x, y, w, h };
    if (w <= 0 || h <= 0) {
        rect z = { 0, 0, 0, 0 };
        return z;
    }
    return r;
}

void chart_weather_layout(int x, int y, int w, int h, int n_facts, int row_h,
                          wx_layout *out)
{
    memset(out, 0, sizeof *out);
    if (w <= 0 || h <= 0)
        return;
    if (n_facts < 0) n_facts = 0;
    if (row_h < 1) row_h = 1;

    int side = h * 3 / 10;
    if (side > WX_ICON_MAX) side = WX_ICON_MAX;
    if (side > w / 2) side = w / 2;
    out->icon = mk_rect(x, y, side, side);
    int tx = x + side + (side > 0 ? WX_GAP : 0), tw = x + w - tx;
    int th = side * 6 / 10;
    out->temp = mk_rect(tx, y, tw, th);
    out->cond = mk_rect(tx, y + th, tw, side - th);

    int cols = n_facts > 3 ? 2 : 1;
    int rows = n_facts > 0 ? (n_facts + cols - 1) / cols : 0;
    int facts_h = rows * row_h;
    int top = y + side + WX_GAP;          /* below the icon block */
    int left = y + h - top;               /* space below it */

    int chart_h = left - (facts_h > 0 ? facts_h + WX_GAP : 0) - row_h;
    int show_facts = facts_h > 0, show_chart = 1;
    if (chart_h < WX_MIN_CHART_H) {
        show_facts = 0;
        chart_h = left - row_h;
        if (chart_h < WX_MIN_CHART_H) {
            show_chart = 0;
            show_facts = facts_h > 0 && facts_h <= left;
        }
    }
    if (show_facts) {
        out->facts = mk_rect(x, top, w, facts_h);
        out->fact_rows = rows;
        out->fact_cols = cols;
        top += facts_h + WX_GAP;
    }
    if (show_chart) {
        out->chart = mk_rect(x, top, w, chart_h);
        out->labels = mk_rect(x, top + chart_h, w, row_h);
    }
}

int chart_now_x(int now, int n, int x0, int w)
{
    if (now < 0 || now >= n)
        return -1;
    return chart_x(now, n, x0, w);
}
