/* widgets.h: draws one widget into its cell (InkView). UI thread only. */
#ifndef PBM_WIDGETS_H
#define PBM_WIDGETS_H

#include "layout.h"
#include "state.h"

#define WIDGET_SHADOW 3   /* px of LGRAY drawn right of and below a cell, inside LAYOUT_GAP */

void widgets_init(void);    /* open the cell fonts */
void widgets_close(void);   /* close them */

/* Draw w into r: shadow, frame, badge, title, description, then the body by
 * kind (tile, line, bar, donut, placeholder). Touches only r grown by
 * WIDGET_SHADOW to the right and bottom. Does not push to the screen. */
void widget_draw(const widget_t *w, rect r);

#endif
