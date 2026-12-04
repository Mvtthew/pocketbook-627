#include "layout.h"

static int clampi(int v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

int layout_flow(int sw, int sh, int header_h, int footer_h, int cols, int rows,
                const layout_span *spans, int n, rect *out, int max)
{
    if (n <= 0 || !out || max <= 0)
        return 0;

    int C = cols > 0 ? (cols < LAYOUT_MAX_COLS ? cols : LAYOUT_MAX_COLS) : (n <= 12 ? 2 : 3);
    int auto_rows = rows <= 0;
    int R = rows > 0 ? (rows < LAYOUT_MAX_ROWS ? rows : LAYOUT_MAX_ROWS) : LAYOUT_MAX_ROWS;

    unsigned char occ[LAYOUT_MAX_ROWS][LAYOUT_MAX_COLS] = { { 0 } };
    int cell_r[LAYOUT_MAX_SHOWN], cell_c[LAYOUT_MAX_SHOWN];
    int cell_w[LAYOUT_MAX_SHOWN], cell_h[LAYOUT_MAX_SHOWN];

    int lim = n;
    if (lim > max) lim = max;
    if (lim > LAYOUT_MAX_SHOWN) lim = LAYOUT_MAX_SHOWN;

    int k = 0, cursor = 0, used = 0;
    for (int i = 0; i < lim; i++) {
        int w = clampi(spans ? spans[i].w : 1, 1, C);
        int h = clampi(spans ? spans[i].h : 1, 1, R);
        int found = -1;
        for (int p = cursor; p < R * C && found < 0; p++) {
            int r = p / C, c = p % C;
            if (c + w > C || r + h > R)
                continue;
            int free_ = 1;
            for (int rr = r; rr < r + h && free_; rr++)
                for (int cc = c; cc < c + w; cc++)
                    if (occ[rr][cc]) { free_ = 0; break; }
            if (free_)
                found = p;
        }
        if (found < 0)
            break;
        int r = found / C, c = found % C;
        for (int rr = r; rr < r + h; rr++)
            for (int cc = c; cc < c + w; cc++)
                occ[rr][cc] = 1;
        cell_r[k] = r; cell_c[k] = c; cell_w[k] = w; cell_h[k] = h;
        if (r + h > used) used = r + h;
        cursor = found;
        k++;
    }

    if (auto_rows)
        R = used > LAYOUT_MIN_ROWS ? used : LAYOUT_MIN_ROWS;

    int aw = sw - 2 * LAYOUT_MARGIN;
    int ah = sh - header_h - footer_h - 2 * LAYOUT_MARGIN;
    int cw = (aw - (C - 1) * LAYOUT_GAP) / C;
    int ch = (ah - (R - 1) * LAYOUT_GAP) / R;
    if (cw <= 0 || ch <= 0)
        return 0;

    for (int i = 0; i < k; i++) {
        out[i].x = LAYOUT_MARGIN + cell_c[i] * (cw + LAYOUT_GAP);
        out[i].y = header_h + LAYOUT_MARGIN + cell_r[i] * (ch + LAYOUT_GAP);
        out[i].w = cell_w[i] * cw + (cell_w[i] - 1) * LAYOUT_GAP;
        out[i].h = cell_h[i] * ch + (cell_h[i] - 1) * LAYOUT_GAP;
    }
    return k;
}
