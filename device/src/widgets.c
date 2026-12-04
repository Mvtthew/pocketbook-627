/* widgets.c: see widgets.h. */
#include <inkview.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "chart.h"
#include "widgets.h"

#define PAD       10          /* inside a cell */
#define GRAY(n)   ((n) * 0x111111)
#define C_WARN    0xCCCCCC
#define C_SHADOW  0xAAAAAA
#define C_FRAME   0xAAAAAA    /* plot frame */
#define C_GRID    0xDDDDDD    /* plot middle line */
#define C_MUTED   0x555555
#define C_MUTED_ON_BLACK 0xAAAAAA

#define PLOT_IN   4           /* data inset inside the plot frame */
#define PLOT_MIN_LEGEND 40    /* plot shorter than this: no legend row */
#define PLOT_MIN  24          /* plot shorter than this: no plot */
#define SWATCH    14
#define LINE_SWATCH 20
#define DASH_ON   6
#define DASH_OFF  4

#define FONT_B   "LiberationSans-Bold"
#define FONT_R   "LiberationSans"

#define N_VAL_FONTS 4
static const int val_sizes[N_VAL_FONTS] = { 72, 56, 40, 28 };

static ifont *f_title;        /* bold 24: title, badge, chart headline */
static ifont *f_val[N_VAL_FONTS];
static ifont *f_r24;          /* unit */
static ifont *f_r20;          /* description, detail, legend, labels */

static ifont *open_font(const char *name, const char *fallback, int size)
{
    ifont *f = OpenFont(name, size, 1);
    if (!f)
        f = OpenFont(fallback, size, 1);
    return f;
}

static int use_font(ifont *f, int color)
{
    if (!f)
        return 0;
    SetFont(f, color);
    return 1;
}

static int font_h(const ifont *f)
{
    return f ? (f->height > 0 ? f->height : f->size) : 0;
}

void widgets_init(void)
{
    f_title = open_font(FONT_B, DEFAULTFONTB, 24);
    for (int i = 0; i < N_VAL_FONTS; i++)
        f_val[i] = open_font(FONT_B, DEFAULTFONTB, val_sizes[i]);
    f_r24 = open_font(FONT_R, DEFAULTFONT, 24);
    f_r20 = open_font(FONT_R, DEFAULTFONT, 20);
}

void widgets_close(void)
{
    ifont **all[] = { &f_title, &f_r24, &f_r20,
                      &f_val[0], &f_val[1], &f_val[2], &f_val[3] };
    for (unsigned i = 0; i < sizeof all / sizeof all[0]; i++) {
        if (*all[i])
            CloseFont(*all[i]);
        *all[i] = NULL;
    }
}

/* ---- helpers --------------------------------------------------------- */

static int muted_color(const widget_t *w)
{
    return w->status == ST_ERROR ? C_MUTED_ON_BLACK : C_MUTED;
}

static void text_center(ifont *f, int color, int x, int y, int w, int h, const char *s)
{
    if (w > 0 && h > 0 && use_font(f, color))
        DrawTextRect(x, y, w, h, s, ALIGN_CENTER | VALIGN_MIDDLE | DOTS);
}

/* Big value plus unit centred in ax..ax+aw-1, vtop..vtop+vh-1 (tile body,
 * donut centre). The unit shares the value's baseline, kept above ylimit. */
static void value_block(const char *value, const char *unit, int ax, int aw,
                        int vtop, int vh, int fg, int ylimit)
{
    if (vh <= 0 || aw <= 0)
        return;

    int uw = 0, ugap = 0;
    if (unit[0] && use_font(f_r24, fg)) {
        uw = StringWidth(unit);
        if (uw > aw / 3)
            uw = aw / 3;
        ugap = 6;
    }
    int avail = aw - uw - ugap;
    if (avail <= 0)
        return;

    ifont *vf = NULL;
    int vw = 0;
    for (int i = 0; i < N_VAL_FONTS; i++) {
        if (!f_val[i])
            continue;
        vf = f_val[i];               /* ends on the smallest one if none fits */
        SetFont(vf, fg);
        vw = StringWidth(value);
        if (vw <= avail && font_h(vf) <= vh)
            break;
    }
    if (!vf)
        return;
    SetFont(vf, fg);

    int clipped = vw > avail;
    if (clipped)
        vw = avail;
    int vfh = font_h(vf);
    if (vfh > vh)
        vfh = vh;
    int vx = ax + (aw - (vw + ugap + uw)) / 2;
    int vy = vtop + (vh - vfh) / 2;
    if (clipped)
        DrawTextRect(vx, vy, vw, vfh, value, ALIGN_LEFT | VALIGN_MIDDLE | DOTS);
    else
        DrawString(vx, vy, value);

    if (uw && use_font(f_r24, fg)) {
        int uy = vy + (vf->baseline - f_r24->baseline);   /* share the baseline */
        int uh = font_h(f_r24);
        if (uy + uh > ylimit)
            uy = ylimit - uh;
        DrawTextRect(vx + vw + ugap, uy, uw, uh, unit, ALIGN_LEFT | VALIGN_TOP | DOTS);
    }
}

/* ---- frame ----------------------------------------------------------- */

/* Shadow, status styling, border, badge, title (and the headline of line/bar
 * charts), description. Returns the y where the body starts. */
static int widget_frame(const widget_t *w, rect r, int *fg_out)
{
    int bg = WHITE, fg = BLACK, border = BLACK, bw = 1;
    const char *badge = "?";
    switch (w->status) {
    case ST_OK:    badge = "OK"; break;
    case ST_WARN:  badge = "WARN";  bg = C_WARN; bw = 3; break;
    case ST_ERROR: badge = "ERROR"; bg = BLACK; fg = WHITE; break;
    case ST_UNKNOWN:
    default:       badge = "?"; fg = DGRAY; border = DGRAY; break;
    }
    *fg_out = fg;

    FillArea(r.x + WIDGET_SHADOW, r.y + r.h, r.w, WIDGET_SHADOW, C_SHADOW);
    FillArea(r.x + r.w, r.y + WIDGET_SHADOW, WIDGET_SHADOW, r.h, C_SHADOW);

    FillArea(r.x, r.y, r.w, r.h, bg);
    for (int i = 0; i < bw; i++)
        DrawRect(r.x + i, r.y + i, r.w - 2 * i, r.h - 2 * i, border);

    int inner_w = r.w - 2 * PAD;
    int title_h = font_h(f_title) + 4;

    /* badge, top-right: outlined box, warn badge filled black */
    int badge_w = 0;
    if (use_font(f_title, fg)) {
        badge_w = StringWidth(badge) + 12;
        if (badge_w > inner_w / 2)
            badge_w = inner_w / 2;
        int bx = r.x + r.w - PAD - badge_w, by = r.y + PAD;
        int tc = fg;
        if (w->status == ST_WARN) {
            FillArea(bx, by, badge_w, title_h, BLACK);
            tc = WHITE;
        } else {
            DrawRect(bx, by, badge_w, title_h, fg);
        }
        SetFont(f_title, tc);
        DrawTextRect(bx, by, badge_w, title_h, badge, ALIGN_CENTER | VALIGN_MIDDLE | DOTS);
    }

    int title_w = inner_w - badge_w - 8;

    /* line/bar headline: "value unit", right-aligned left of the badge */
    if ((w->kind == W_LINE || w->kind == W_BAR) && w->value[0] && title_w > 0 &&
        use_font(f_title, fg)) {
        char head[sizeof w->value + sizeof w->unit + 1];
        snprintf(head, sizeof head, "%s%s%s", w->value, w->unit[0] ? " " : "", w->unit);
        int hw = StringWidth(head);
        int cap = w->title[0] ? title_w / 2 : title_w;
        if (hw > cap)
            hw = cap;
        if (hw > 0) {
            DrawTextRect(r.x + PAD + title_w - hw, r.y + PAD, hw, title_h, head,
                         ALIGN_RIGHT | VALIGN_MIDDLE | DOTS);
            title_w -= hw + 8;
        }
    }

    /* title, top-left */
    if (title_w > 0 && use_font(f_title, fg))
        DrawTextRect(r.x + PAD, r.y + PAD, title_w, title_h, w->title,
                     ALIGN_LEFT | VALIGN_MIDDLE | DOTS);

    int top = r.y + PAD + title_h + 4;

    /* description: one muted line, only in cells of 150 px and more */
    if (w->description[0] && r.h >= 150 && inner_w > 0 && use_font(f_r20, muted_color(w))) {
        int dh = font_h(f_r20) + 2;
        DrawTextRect(r.x + PAD, top, inner_w, dh, w->description,
                     ALIGN_LEFT | VALIGN_MIDDLE | DOTS);
        top += dh + 4;
    }
    return top;
}

/* Detail line at the bottom of the cell. Returns the y the body must stay
 * above (cell bottom minus PAD, minus the detail row when there is one). */
static int detail_row(const widget_t *w, rect r, int fg)
{
    int bot = r.y + r.h - PAD;
    if (!w->detail[0])
        return bot;
    int dh = font_h(f_r20) + 4;
    if (use_font(f_r20, fg))
        DrawTextRect(r.x + PAD, bot - dh, r.w - 2 * PAD, dh, w->detail,
                     ALIGN_LEFT | VALIGN_MIDDLE | DOTS);
    return bot - dh - 4;
}

/* ---- tile ------------------------------------------------------------ */

static void tile_body(const widget_t *w, rect r, int top, int fg)
{
    int detail_h = font_h(f_r20) + 4;
    detail_row(w, r, fg);
    int vbot = r.y + r.h - PAD - detail_h - 4;
    value_block(w->value[0] ? w->value : "?", w->unit, r.x + PAD, r.w - 2 * PAD,
                top, vbot - top, fg, r.y + r.h - PAD);
}

/* ---- line drawing ---------------------------------------------------- */

/* One segment, `thick` px wide (offset across the main direction), solid or
 * dashed. The dash phase runs on across segments, so short segments of a
 * long series still show the pattern (DrawDashLine restarts it per call). */
static void seg(int x0, int y0, int x1, int y1, int color, int thick, int dashed, int *phase)
{
    int dx = x1 - x0, dy = y1 - y0;
    int horiz = abs(dx) >= abs(dy);
    int len = horiz ? abs(dx) : abs(dy);
    for (int t = 0; t < thick; t++) {
        int o = t - (thick - 1) / 2;
        int ox = horiz ? 0 : o, oy = horiz ? o : 0;
        if (!dashed || len == 0) {
            if (!dashed || (*phase % (DASH_ON + DASH_OFF)) < DASH_ON)
                DrawLine(x0 + ox, y0 + oy, x1 + ox, y1 + oy, color);
            continue;
        }
        int run = -1;
        for (int j = 0; j <= len + 1; j++) {
            int on = j <= len && ((*phase + j) % (DASH_ON + DASH_OFF)) < DASH_ON;
            if (on && run < 0)
                run = j;
            if (!on && run >= 0) {
                int a = run, b = j - 1;
                DrawLine(x0 + dx * a / len + ox, y0 + dy * a / len + oy,
                         x0 + dx * b / len + ox, y0 + dy * b / len + oy, color);
                run = -1;
            }
        }
    }
    *phase += len;
}

static int line_thick(int s) { return s == 0 ? 3 : 2; }

/* ---- chart cell ------------------------------------------------------ */

typedef struct {
    int x, y, w, h;      /* inner data area, inside frame + PLOT_IN */
} plot_box;

static void legend_row(const widget_t *w, const chart_entry *e, int n, int x, int y,
                       int width, int h)
{
    if (!use_font(f_r20, BLACK))
        return;
    int right = x + width;
    for (int i = 0; i < n; i++) {
        int sw = w->kind == W_LINE ? LINE_SWATCH : SWATCH;
        int lw = StringWidth(e[i].label);
        if (x + sw + 6 + lw > right)
            break;
        int sy = y + (h - SWATCH) / 2;
        if (w->kind == W_LINE) {
            int phase = 0;
            int s = e[i].index;
            seg(x, sy + SWATCH / 2, x + sw - 1, sy + SWATCH / 2, e[i].color,
                line_thick(s), s == 2, &phase);
        } else {
            FillArea(x, sy, SWATCH, SWATCH, e[i].color);
            DrawRect(x, sy, SWATCH, SWATCH, BLACK);
        }
        SetFont(f_r20, BLACK);
        DrawTextRect(x + sw + 6, y, lw, h, e[i].label, ALIGN_LEFT | VALIGN_MIDDLE);
        x += sw + 6 + lw + 14;
    }
}

static int bar_ncat(const widget_t *w)
{
    int ncat = 0;
    for (int s = 0; s < w->n_series && s < PBM_MAX_SERIES; s++)
        if (w->series[s].n > ncat)
            ncat = w->series[s].n;
    return ncat > PBM_MAX_BARS ? PBM_MAX_BARS : ncat;
}

/* Lays out the white chart area between top and the detail row: plot (with
 * frame and grid line), bar labels row, legend row. Fills *pb with the data
 * area and returns 1, or 0 when there is no room for a plot. Label and
 * legend rows are drawn here; *lab_y is where the labels row starts (or -1). */
static int chart_area(const widget_t *w, rect r, int top, int fg, plot_box *pb, int *lab_y)
{
    int bot = detail_row(w, r, fg);
    int ax = r.x + PAD, aw = r.w - 2 * PAD;
    if (aw <= 2 * PLOT_IN + 2 || bot - top < PLOT_MIN)
        return 0;

    chart_entry ent[PBM_MAX_SEGMENTS];
    int n_leg = chart_legend(w, ent, PBM_MAX_SEGMENTS);
    int leg_h = n_leg > 0 ? (font_h(f_r20) > SWATCH ? font_h(f_r20) : SWATCH) + 4 : 0;

    int lab_h = 0;
    if (w->kind == W_BAR && w->n_labels > 0) {
        int ncat = bar_ncat(w);
        if (ncat > 0 && (aw - 2 * PLOT_IN) / ncat >= 24)
            lab_h = font_h(f_r20) + 2;
    }

    int ph = bot - top - lab_h - leg_h;
    if (ph < PLOT_MIN_LEGEND && leg_h) {
        ph += leg_h;
        leg_h = 0;
    }
    if (ph < PLOT_MIN)
        return 0;

    /* always white, whatever the status: grays keep their contrast */
    FillArea(ax, top, aw, ph + lab_h + leg_h, WHITE);
    DrawRect(ax, top, aw, ph, C_FRAME);
    if (w->kind != W_DONUT)
        DrawDashLine(ax + 1, top + ph / 2, ax + aw - 2, top + ph / 2, C_GRID, 4, 4);

    pb->x = ax + PLOT_IN;
    pb->y = top + PLOT_IN;
    pb->w = aw - 2 * PLOT_IN;
    pb->h = ph - 2 * PLOT_IN;
    *lab_y = lab_h ? top + ph : -1;

    if (leg_h)
        legend_row(w, ent, n_leg, ax + 4, top + ph + lab_h, aw - 8, leg_h);
    return 1;
}

/* ---- line ------------------------------------------------------------ */

static void line_body(const widget_t *w, rect r, int top, int fg)
{
    plot_box p;
    int lab_y;
    if (!chart_area(w, r, top, fg, &p, &lab_y))
        return;

    int ns = w->n_series < PBM_MAX_SERIES ? w->n_series : PBM_MAX_SERIES;
    int big = 0;
    for (int s = 0; s < ns; s++)
        if (w->series[s].n > big)
            big = w->series[s].n;
    if (big > PBM_MAX_POINTS)
        big = PBM_MAX_POINTS;
    if (big == 0) {
        text_center(f_r20, C_MUTED, p.x, p.y, p.w, p.h, "no data");
        return;
    }

    float lo, hi;
    chart_range(w, &lo, &hi);

    /* later series under earlier ones: series 0 (thick, black) ends on top */
    for (int s = ns - 1; s >= 0; s--) {
        const series_t *se = &w->series[s];
        int n = se->n > PBM_MAX_POINTS ? PBM_MAX_POINTS : se->n;
        if (n <= 0)
            continue;
        int color = chart_shade(s, se->shade);
        int off = big - n;              /* newest points line up on the right */
        if (n == 1) {
            int x = chart_x(off, big, p.x, p.w), y = chart_y(se->v[0], lo, hi, p.y, p.h);
            FillArea(x - 3, y - 3, 6, 6, color);
            continue;
        }
        int phase = 0;
        int px = chart_x(off, big, p.x, p.w), py = chart_y(se->v[0], lo, hi, p.y, p.h);
        for (int i = 1; i < n; i++) {
            int x = chart_x(off + i, big, p.x, p.w), y = chart_y(se->v[i], lo, hi, p.y, p.h);
            seg(px, py, x, y, color, line_thick(s), s == 2, &phase);
            px = x;
            py = y;
        }
    }
}

/* ---- bar ------------------------------------------------------------- */

static void bar_body(const widget_t *w, rect r, int top, int fg)
{
    plot_box p;
    int lab_y;
    if (!chart_area(w, r, top, fg, &p, &lab_y))
        return;

    int ns = w->n_series < PBM_MAX_SERIES ? w->n_series : PBM_MAX_SERIES;
    int ncat = bar_ncat(w);
    if (ncat == 0) {
        text_center(f_r20, C_MUTED, p.x, p.y, p.w, p.h, "no data");
        return;
    }

    float lo, hi;
    chart_range(w, &lo, &hi);
    float zero = 0.0f < lo ? lo : (0.0f > hi ? hi : 0.0f);
    int base = chart_y(zero, lo, hi, p.y, p.h);

    for (int s = 0; s < ns; s++) {
        const series_t *se = &w->series[s];
        int color = chart_shade(s, se->shade);
        for (int k = 0; k < se->n && k < ncat; k++) {
            int bx, bw;
            chart_bar_x(k, s, ncat, ns, p.x, p.w, &bx, &bw);
            int y = chart_y(se->v[k], lo, hi, p.y, p.h);
            int y0 = y < base ? y : base;
            int bh = abs(y - base) + 1;
            FillArea(bx, y0, bw, bh, color);
            if (bw >= 3)
                DrawRect(bx, y0, bw, bh, BLACK);
        }
    }

    if (lab_y >= 0 && use_font(f_r20, BLACK)) {
        int lh = font_h(f_r20) + 2;
        int nl = w->n_labels < ncat ? w->n_labels : ncat;
        for (int k = 0; k < nl; k++) {
            int cx0 = p.x + k * p.w / ncat, cx1 = p.x + (k + 1) * p.w / ncat;
            if (w->labels[k][0])
                DrawTextRect(cx0, lab_y, cx1 - cx0, lh, w->labels[k],
                             ALIGN_CENTER | VALIGN_MIDDLE | DOTS);
        }
    }
}

/* ---- donut ----------------------------------------------------------- */

static void donut_body(const widget_t *w, rect r, int top, int fg)
{
    plot_box p;
    int lab_y;
    if (!chart_area(w, r, top, fg, &p, &lab_y))
        return;

    int R = (p.w < p.h ? p.w : p.h) / 2 - 2;
    if (R < 4)
        return;
    int ri = R * 3 / 5;
    int cx = p.x + p.w / 2, cy = p.y + p.h / 2;

    float ends[PBM_MAX_SEGMENTS];
    int n = chart_donut_prepare(w, ends);
    int colors[PBM_MAX_SEGMENTS];
    for (int i = 0; i < n; i++)
        colors[i] = chart_shade(i, w->segments[i].shade);

    int r2 = R * R;
    int in2 = n > 0 ? ri * ri : (R - 2) * (R - 2);   /* no data: 2 px ring */
    for (int y = -R; y <= R; y++) {
        int run_x = 0, run_c = -1;
        for (int x = -R; x <= R + 1; x++) {
            int c = -1;
            int d2 = x * x + y * y;
            if (x <= R && d2 <= r2 && d2 >= in2)
                c = n > 0 ? colors[chart_donut_index(x, y, ends, n)] : C_FRAME;
            if (c != run_c) {
                if (run_c >= 0)
                    DrawLine(cx + run_x, cy + y, cx + x - 1, cy + y, run_c);
                run_c = c;
                run_x = x;
            }
        }
    }

    if (n == 0) {
        text_center(f_r20, C_MUTED, p.x, p.y, p.w, p.h, "no data");
        return;
    }
    if (w->value[0]) {
        int vw = ri * 8 / 5, vh = ri * 6 / 5;
        value_block(w->value, w->unit, cx - vw / 2, vw, cy - vh / 2, vh, BLACK,
                    cy + vh / 2);
    }
}

/* ---- placeholder ----------------------------------------------------- */

static void placeholder_body(const widget_t *w, rect r, int top)
{
    char msg[64];
    snprintf(msg, sizeof msg, "unsupported: %s", w->type);
    text_center(f_r20, muted_color(w), r.x + PAD, top, r.w - 2 * PAD,
                r.y + r.h - PAD - top, msg);
}

/* ---- entry ----------------------------------------------------------- */

void widget_draw(const widget_t *w, rect r)
{
    if (!w || r.w <= 0 || r.h <= 0)
        return;
    int fg;
    int top = widget_frame(w, r, &fg);
    switch (w->kind) {
    case W_TILE:  tile_body(w, r, top, fg); break;
    case W_LINE:  line_body(w, r, top, fg); break;
    case W_BAR:   bar_body(w, r, top, fg); break;
    case W_DONUT: donut_body(w, r, top, fg); break;
    case W_OTHER:
    default:      placeholder_body(w, r, top); break;
    }
}
