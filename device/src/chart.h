/* chart.h: chart geometry and grays. Pure C, no InkView; host tested. */
#ifndef PBM_CHART_H
#define PBM_CHART_H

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

#endif
