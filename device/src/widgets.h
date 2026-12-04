/* widgets.h: draws one widget into its cell (InkView). UI thread only. */
#ifndef PBM_WIDGETS_H
#define PBM_WIDGETS_H

#include "image.h"
#include "layout.h"
#include "state.h"

#define WIDGET_SHADOW 3   /* px of LGRAY drawn right of and below a cell, inside LAYOUT_GAP */

void widgets_init(void);    /* open the cell fonts */
void widgets_close(void);   /* close them, free the map image */

/* The map image (one per state, protocol.md `### map`). Takes ownership of
 * img (NULL is ignored): copies it into an 8 bpp bitmap for DrawBitmap, or
 * keeps the pixels when NewBitmap8 fails or returns another size. Replaces
 * the previous image. */
void widgets_set_image(pbm_image *img);
/* The last download error, "" when ok; shown while a map has no image. */
void widgets_set_image_error(const char *err);
/* Bumped by both setters: a shown map widget must be redrawn when it changes. */
unsigned widgets_image_gen(void);

/* 1 when a and b differ only in `src` and both would be drawn as the
 * cached image: the screen looks the same until the new image is taken
 * (widgets_image_gen then moves), so ui.c does not redraw for it. */
int widgets_map_same_look(const widget_t *a, const widget_t *b);

/* Draw w into r: shadow, frame, badge, title, description, then the body by
 * kind (tile, line, bar, donut, weather, map message, placeholder). The map
 * the cached image belongs to (same img_owner or src, and its size) is
 * drawn as the image instead (no
 * frame or shadow; the badge unless the status is ok). Touches only r grown by
 * WIDGET_SHADOW to the right and bottom. Does not push to the screen. */
void widget_draw(const widget_t *w, rect r);

#endif
