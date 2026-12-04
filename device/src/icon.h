/* icon.h: weather icons as lists of simple shapes. Pure C, no InkView; host
 * tested. The renderer (widgets.c) draws the shapes in order. */
#ifndef PBM_ICON_H
#define PBM_ICON_H

/* Enough for every icon. */
#define ICON_MAX_SHAPES 40

/* Smaller boxes give no shapes. */
#define ICON_MIN_SIZE 16

typedef enum { SH_DISC, SH_LINE, SH_RECT } shape_kind;

/* One shape, in screen pixels.
 *   SH_DISC: filled disc, centre (x0, y0), radius r (pixels with
 *            dx*dx + dy*dy <= r*r).
 *   SH_LINE: line from (x0, y0) to (x1, y1), `thick` px wide (thick >= 1),
 *            for seg(): offsets -(thick-1)/2 .. thick/2 across the main
 *            direction.
 *   SH_RECT: filled rectangle, corners (x0, y0) and (x1, y1), both inclusive
 *            (x0 <= x1, y0 <= y1).
 * color: a gray as 0xRRGGBB with R == G == B, the same convention as
 * chart_shade and GRAY(n) in widgets.c; all icon grays are multiples of
 * 0x111111 (one of the 16 panel levels). Unused fields are 0. */
typedef struct {
    shape_kind k;
    int x0, y0, x1, y1, r, thick, color;
} icon_shape;

/* Shapes of weather icon `icon` ("clear", "partly", "cloudy", "fog",
 * "drizzle", "rain", "sleet", "snow", "thunder"; night != 0 gives the moon
 * variants of "clear" and "partly") inside the size x size box at (x, y):
 * every shape stays within x..x+size-1, y..y+size-1. Later shapes cover
 * earlier ones (a black disc under a slightly smaller gray one is an
 * outline). The shapes assume a white background: the moon's cut-out is a
 * white disc and the outlines are black.
 * Returns the number written, at most max; 0 for an unknown, NULL or empty
 * icon, size < ICON_MIN_SIZE, out NULL or max <= 0. */
int icon_shapes(const char *icon, int night, int x, int y, int size,
                icon_shape *out, int max);

#endif
