#ifndef PBM_LAYOUT_H
#define PBM_LAYOUT_H

/* Pure grid geometry. No InkView here, so it is unit tested on the host. */

#define LAYOUT_MARGIN     12   /* outer margin (left/right, below header, above footer) */
#define LAYOUT_GAP        12   /* gap between cells */
#define LAYOUT_MAX_COLS   4
#define LAYOUT_MAX_ROWS   6
#define LAYOUT_MIN_ROWS   3    /* auto rows never fewer: few widgets stay 280 px tall */
#define LAYOUT_MAX_SHOWN  (LAYOUT_MAX_COLS * LAYOUT_MAX_ROWS)   /* 24 */

typedef struct { int x, y, w, h; } rect;
typedef struct { int w, h; } layout_span;   /* size in cells */

/* Place n widgets in a grid between a header of header_h px and a footer of
 * footer_h px on a sw x sh screen.
 *   cols: 1..LAYOUT_MAX_COLS (larger is cut), 0 = auto: n <= 12 ? 2 : 3.
 *   rows: 1..LAYOUT_MAX_ROWS (larger is cut), 0 = auto: the rows the placed
 *         widgets use, at least LAYOUT_MIN_ROWS, at most LAYOUT_MAX_ROWS.
 *   spans[i]: widget i's size; < 1 counts as 1, w is cut to cols, h to the
 *         row limit. spans may be NULL (all 1x1).
 * In order, each widget goes to the first cell, left to right and top to
 * bottom starting at the previous widget's cell, where it fits without
 * overlapping. Stops at the first widget that does not fit, so the placed
 * widgets are always 0..k-1. Writes at most max rects and returns k
 * (0 if n <= 0, out is NULL or the cells would be empty). */
int layout_flow(int sw, int sh, int header_h, int footer_h, int cols, int rows,
                const layout_span *spans, int n, rect *out, int max);

#endif
