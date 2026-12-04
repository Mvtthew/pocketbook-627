/* chart.h: chart geometry and grays. Pure C, no InkView; host tested. */
#ifndef PBM_CHART_H
#define PBM_CHART_H

#include "layout.h"   /* rect */
#include "state.h"

#define CHART_N_PALETTE 6

typedef struct {
    const char *label;   /* points into the widget */
    int color;           /* 0xRRGGBB gray */
    int index;           /* series or segment index (line style follows it) */
} chart_entry;

/* Gray for series/segment `index`: shade 0..15 -> shade * 0x111111 (cut to
 * 0..15) when shade >= 0, else palette[index % 6] =
 * {0x000000, 0xAAAAAA, 0x555555, 0xDDDDDD, 0x333333, 0x888888}. */
int chart_shade(int index, int shade);

/* y range of a line/bar widget: min/max when given, else the data of all
 * series. Bars: lo is raised to at most 0 / hi lowered to at least 0 when not
 * given (bars grow from 0). No data and no bounds: 0..1. lo > hi: swapped.
 * lo == hi: widened to lo-1..hi+1. */
void chart_range(const widget_t *w, float *lo, float *hi);

/* x of point i of n in a plot from x0, width w: 0 -> x0, n-1 -> x0+w-1;
 * n <= 1 -> x0 + w/2. */
int chart_x(int i, int n, int x0, int w);

/* y of v in a plot from y0, height h: hi -> y0, lo -> y0+h-1, clamped. */
int chart_y(float v, float lo, float hi, int y0, int h);

/* Bar of category k, series s: x and width inside x0..x0+w-1 with ncat
 * categories and nseries series side by side; about 1/5 of each category is
 * gap; width >= 1; bars stay inside the category. They do not overlap
 * while gw - gw/5 >= nseries (gw = the category width); in narrower
 * categories the series are squeezed in and may share x. */
void chart_bar_x(int k, int s, int ncat, int nseries, int x0, int w, int *bx, int *bw);

/* Donut: ends[i] = cumulative share (0..1] at the end of segment i.
 * Returns n_segments, or 0 when the sum is <= 0 (nothing to draw). */
int chart_donut_prepare(const widget_t *w, float ends[PBM_MAX_SEGMENTS]);

/* Segment under the pixel at (dx, dy) from the centre (dy grows down):
 * angle measured clockwise from 12 o'clock; first i with angle/360 < ends[i],
 * else n-1. */
int chart_donut_index(int dx, int dy, const float *ends, int n);

/* Legend entries of a chart widget (none when w->legend is 0 or the kind is
 * not a chart): series labels (line, bar) or segment labels (donut), in order,
 * empty labels left out, at most max. Returns the count. */
int chart_legend(const widget_t *w, chart_entry *out, int max);

/* Regions of a weather widget body. A region with w == 0 or h == 0 is not
 * drawn (all its fields are 0). */
typedef struct {
    rect icon;     /* square, top left */
    rect temp;     /* right of the icon, upper part */
    rect cond;     /* right of the icon, under temp */
    rect facts;    /* full width, fact_rows * row_h tall */
    rect chart;    /* full width, the rest; at least WX_MIN_CHART_H tall */
    rect labels;   /* full width, row_h tall, right under the chart */
    int fact_rows, fact_cols;   /* 0 when there are no facts */
} wx_layout;

#define WX_GAP          8     /* between the top, facts and chart blocks */
#define WX_MIN_CHART_H  120
#define WX_ICON_MAX     260   /* largest icon side */

/* Lay out a weather body in x, y, w, h. From the top:
 *   - the icon square, side min(h * 3 / 10, WX_ICON_MAX, w / 2); temp (the
 *     upper 60 %) and cond (the rest) beside it, to the right edge;
 *   - the facts: 1 column, or 2 when n_facts > 3, row_h per row;
 *   - the chart (the rest) and the labels row (row_h) under it.
 * When the chart would be less than WX_MIN_CHART_H tall the facts are
 * dropped; when it still is, the chart and labels are dropped instead (and
 * the facts are kept if they fit). Facts that do not fit are dropped.
 * n_facts < 0 counts as 0, row_h < 1 as 1. Nothing is negative; w or h <= 0
 * gives an all-zero layout. */
void chart_weather_layout(int x, int y, int w, int h, int n_facts, int row_h,
                          wx_layout *out);

/* x of the "now" point: -1 when now < 0 or now >= n, else
 * chart_x(now, n, x0, w). */
int chart_now_x(int now, int n, int x0, int w);

#endif
