/* widgets.c: see widgets.h. */
#include <inkview.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "chart.h"
#include "icon.h"
#include "image.h"
#include "log.h"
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
static ifont *f_big;          /* bold 96: weather temperature (falls back to f_val[0]) */

/* The downloaded map image (protocol.md `### map`). bm is an 8 bpp bitmap
 * for DrawBitmap (from NewBitmap8, or built by hand when that fails or
 * returns another size); only when that malloc fails too is bm NULL and
 * px (w*h bytes) kept for the run-drawing fallback. */
static struct {
    char src[256];
    char owner[130];     /* img_owner of the widget it was downloaded for */
    int w, h;
    ibitmap *bm;
    unsigned char *px;
    char err[128];
    int body_shown;      /* the last img_main map drawn showed text, not the image */
    unsigned gen;
    unsigned drawn_gen;  /* gen when map_draw last drew it into the buffer */
} img;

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
    f_big = OpenFont(FONT_B, 96, 1);
    if (!f_big)
        LOGW("font %s 96 did not open, weather uses %d", FONT_B, val_sizes[0]);
}

static void image_drop(void)
{
    free(img.bm);        /* NewBitmap8 or by hand: one malloc'd block (header + data[]) */
    free(img.px);
    img.bm = NULL;
    img.px = NULL;
    img.src[0] = '\0';
    img.owner[0] = '\0';
    img.w = img.h = 0;
}

/* An 8 bpp w x h bitmap for DrawBitmap: NewBitmap8, or built by hand when
 * that fails or returns another size (NewBitmap8 once gave 91x107 for 92x108
 * on the device; inkview.h: width, height, depth, scanline as unsigned
 * short, then data[]). One malloc'd block: free() it. *path (may be NULL)
 * gets 0 NewBitmap8, 1 by hand, 2 out of memory (NULL). */
static ibitmap *bitmap8_new(int w, int h, int *path)
{
    static int warned;
    int p = 0;
    ibitmap *bm = NewBitmap8(w, h);
    if (bm && (bm->width != w || bm->height != h || bm->depth != 8 || bm->scanline < w)) {
        if (!warned)
            LOGW("img: NewBitmap8(%d,%d) gave %dx%d depth %d scanline %d, building by hand",
                 w, h, bm->width, bm->height, bm->depth, bm->scanline);
        warned = 1;
        free(bm);
        bm = NULL;
    }
    if (!bm) {
        p = 1;
        bm = malloc(sizeof(ibitmap) + (size_t)w * (size_t)h);
        if (bm) {
            bm->width = (unsigned short)w;
            bm->height = (unsigned short)h;
            bm->depth = 8;
            bm->scanline = (unsigned short)w;
        } else {
            p = 2;
        }
    }
    if (path)
        *path = p;
    return bm;
}

void widgets_set_image(pbm_image *im)
{
    if (!im)
        return;
    image_drop();
    if (!im->px || !img_dims_ok(im->w, im->h)) {
        LOGW("img: bad image %dx%d dropped", im->w, im->h);
        img_free(im);
        img.gen++;
        return;
    }
    snprintf(img.src, sizeof img.src, "%s", im->src);
    snprintf(img.owner, sizeof img.owner, "%s", im->owner);
    img.w = im->w;
    img.h = im->h;

    static int logged_path = -1;      /* 0 NewBitmap8, 1 by hand, 2 runs */
    int path = 0;
    ibitmap *bm = bitmap8_new(im->w, im->h, &path);
    if (path != logged_path) {
        static const char *const names[] = { "NewBitmap8", "ibitmap by hand",
                                             "line runs (out of memory)" };
        if (path == 2)
            LOGW("img: %dx%d drawn with %s", im->w, im->h, names[path]);
        else
            LOGI("img: %dx%d drawn with %s", im->w, im->h, names[path]);
        logged_path = path;
    }
    if (bm) {
        for (int y = 0; y < im->h; y++)
            memcpy(bm->data + (size_t)y * bm->scanline, im->px + (size_t)y * im->w,
                   (size_t)im->w);
        img.bm = bm;
    } else {
        img.px = im->px;     /* keep the pixels, free the rest */
        im->px = NULL;
    }
    img_free(im);
    img.gen++;
}

void widgets_set_image_error(const char *err)
{
    snprintf(img.err, sizeof img.err, "%s", err ? err : "");
    /* the error only shows on the img_main map drawn as text: no redraw
     * for it while that map shows the cached image */
    if ((!img.bm && !img.px) || img.body_shown)
        img.gen++;
}

unsigned widgets_image_gen(void)
{
    return img.gen;
}

void widgets_close(void)
{
    ifont **all[] = { &f_title, &f_r24, &f_r20, &f_big,
                      &f_val[0], &f_val[1], &f_val[2], &f_val[3] };
    for (unsigned i = 0; i < sizeof all / sizeof all[0]; i++) {
        if (*all[i])
            CloseFont(*all[i]);
        *all[i] = NULL;
    }
    image_drop();
    widgets_replay_end();
    img.err[0] = '\0';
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
 * donut centre, weather temperature). The value uses the first of the nf
 * fonts that fits (else the last one); the unit shares the value's
 * baseline, kept above ylimit. */
static void value_block_f(ifont *const *fonts, int nf, const char *value, const char *unit,
                          int ax, int aw, int vtop, int vh, int fg, int ylimit)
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
    for (int i = 0; i < nf; i++) {
        if (!fonts[i])
            continue;
        vf = fonts[i];               /* ends on the smallest one if none fits */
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

static void value_block(const char *value, const char *unit, int ax, int aw,
                        int vtop, int vh, int fg, int ylimit)
{
    value_block_f(f_val, N_VAL_FONTS, value, unit, ax, aw, vtop, vh, fg, ylimit);
}

/* ---- frame ----------------------------------------------------------- */

typedef struct {
    int bg, fg, border, bw;
    const char *badge;
} status_style;

static status_style style_of(tile_status st)
{
    status_style s = { WHITE, BLACK, BLACK, 1, "?" };
    switch (st) {
    case ST_OK:    s.badge = "OK"; break;
    case ST_WARN:  s.badge = "WARN";  s.bg = C_WARN; s.bw = 3; break;
    case ST_ERROR: s.badge = "ERROR"; s.bg = BLACK; s.fg = WHITE; break;
    case ST_UNKNOWN:
    default:       s.badge = "?"; s.fg = DGRAY; s.border = DGRAY; break;
    }
    return s;
}

/* Status badge in the top-right corner of r: an outlined box, filled black
 * for WARN. fill: fill the box with the status background first (over an
 * image). Returns its width (0 when there is no font). */
static int badge_draw(const widget_t *w, rect r, int fill)
{
    status_style st = style_of(w->status);
    int inner_w = r.w - 2 * PAD;
    int title_h = font_h(f_title) + 4;
    if (!use_font(f_title, st.fg))
        return 0;
    int badge_w = StringWidth(st.badge) + 12;
    if (badge_w > inner_w / 2)
        badge_w = inner_w / 2;
    if (badge_w <= 0)
        return 0;
    int bx = r.x + r.w - PAD - badge_w, by = r.y + PAD;
    int tc = st.fg;
    if (w->status == ST_WARN) {
        FillArea(bx, by, badge_w, title_h, BLACK);
        tc = WHITE;
    } else {
        if (fill)
            FillArea(bx, by, badge_w, title_h, st.bg);
        DrawRect(bx, by, badge_w, title_h, st.fg);
    }
    SetFont(f_title, tc);
    DrawTextRect(bx, by, badge_w, title_h, st.badge, ALIGN_CENTER | VALIGN_MIDDLE | DOTS);
    return badge_w;
}

/* Shadow, status styling, border, badge, title (and the headline of line/bar
 * charts), description. Returns the y where the body starts. */
static int widget_frame(const widget_t *w, rect r, int *fg_out)
{
    status_style st = style_of(w->status);
    int fg = st.fg;
    *fg_out = fg;

    FillArea(r.x + WIDGET_SHADOW, r.y + r.h, r.w, WIDGET_SHADOW, C_SHADOW);
    FillArea(r.x + r.w, r.y + WIDGET_SHADOW, WIDGET_SHADOW, r.h, C_SHADOW);

    FillArea(r.x, r.y, r.w, r.h, st.bg);
    for (int i = 0; i < st.bw; i++)
        DrawRect(r.x + i, r.y + i, r.w - 2 * i, r.h - 2 * i, st.border);

    int inner_w = r.w - 2 * PAD;
    int title_h = font_h(f_title) + 4;

    int badge_w = badge_draw(w, r, 0);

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

/* ---- weather --------------------------------------------------------- */

/* Filled disc: pixels with dx*dx + dy*dy <= r*r, one DrawLine per row. */
static void disc(int cx, int cy, int r, int color)
{
    if (r < 0)
        return;
    int r2 = r * r, dx = r;
    for (int dy = 0; dy <= r; dy++) {
        while (dx > 0 && dx * dx + dy * dy > r2)
            dx--;
        DrawLine(cx - dx, cy - dy, cx + dx, cy - dy, color);
        if (dy)
            DrawLine(cx - dx, cy + dy, cx + dx, cy + dy, color);
    }
}

static void weather_icon(const widget_t *w, rect b)
{
    icon_shape sh[ICON_MAX_SHAPES];
    int n = icon_shapes(w->icon, w->night, b.x, b.y, b.w, sh, ICON_MAX_SHAPES);
    if (n <= 0)
        return;
    if (w->status == ST_ERROR)          /* icons assume a white background */
        FillArea(b.x, b.y, b.w, b.h, WHITE);
    for (int i = 0; i < n; i++) {
        const icon_shape *k = &sh[i];
        int phase = 0;
        switch (k->k) {
        case SH_DISC: disc(k->x0, k->y0, k->r, k->color); break;
        case SH_LINE: seg(k->x0, k->y0, k->x1, k->y1, k->color,
                          k->thick < 1 ? 1 : k->thick, 0, &phase); break;
        case SH_RECT: FillArea(k->x0, k->y0, k->x1 - k->x0 + 1, k->y1 - k->y0 + 1,
                               k->color); break;
        }
    }
}

static void weather_facts(const widget_t *w, rect b, int rows, int cols, int row_h, int fg)
{
    if (rows <= 0 || cols <= 0)
        return;
    int gap = cols > 1 ? 24 : 0;
    int cw = (b.w - gap * (cols - 1)) / cols;
    int n = w->n_facts < rows * cols ? w->n_facts : rows * cols;
    for (int i = 0; i < n && cw > 0; i++) {
        const fact_t *f = &w->facts[i];
        int c = i / rows, rw = i % rows;
        int x = b.x + c * (cw + gap), y = b.y + rw * row_h;
        int vw = 0;
        if (f->value[0] && use_font(f_title, fg)) {
            vw = StringWidth(f->value);
            if (vw > cw / 2)
                vw = cw / 2;
            DrawTextRect(x + cw - vw, y, vw, row_h, f->value,
                         ALIGN_RIGHT | VALIGN_MIDDLE | DOTS);
        }
        int lw = cw - vw - (vw ? 8 : 0);
        if (lw > 0 && use_font(f_r24, muted_color(w)))
            DrawTextRect(x, y, lw, row_h, f->label, ALIGN_LEFT | VALIGN_MIDDLE | DOTS);
    }
}

static void weather_chart(const widget_t *w, rect c, rect lab)
{
    /* always white, whatever the status */
    FillArea(c.x, c.y, c.w, c.h + lab.h, WHITE);

    int n = w->n_series > 0 ? w->series[0].n : 0;
    if (n > PBM_MAX_BARS)
        n = PBM_MAX_BARS;
    if (c.w <= 2 * PLOT_IN + 2 || c.h <= 2 * PLOT_IN + 2) {
        DrawRect(c.x, c.y, c.w, c.h, C_FRAME);
        return;
    }

    /* one slot per point; points sit in the slot centres, so the marks and
     * labels of the first and last point stay inside */
    int slot = n > 0 ? (c.w - 2 * PLOT_IN) / n : 0;
    int hx = slot / 2 > PLOT_IN ? slot / 2 : PLOT_IN;
    int px = c.x + hx, pw = c.w - 2 * hx;
    int fh = font_h(f_r20);
    int ins = fh + 4;
    if (c.h - 2 * ins < PLOT_MIN)
        ins = PLOT_IN;
    int py = c.y + ins, ph = c.h - 2 * ins;
    if (pw < 1)
        pw = 1;
    if (ph < 1)
        ph = 1;

    int now_x = chart_now_x(w->now, n, px, pw);
    if (now_x > c.x + 1)
        FillArea(c.x + 1, c.y + 1, now_x - c.x - 1, c.h - 2, GRAY(14));
    DrawRect(c.x, c.y, c.w, c.h, C_FRAME);
    if (n == 0) {
        text_center(f_r20, C_MUTED, c.x, c.y, c.w, c.h, "no data");
        return;
    }
    if (now_x >= 0)
        FillArea(now_x - 1, c.y + 1, 2, c.h - 2, BLACK);

    float lo, hi;
    chart_range(w, &lo, &hi);
    const series_t *se = &w->series[0];
    int xs[PBM_MAX_BARS], ys[PBM_MAX_BARS];
    for (int i = 0; i < n; i++) {
        xs[i] = chart_x(i, n, px, pw);
        ys[i] = chart_y(se->v[i], lo, hi, py, ph);
    }

    int phase = 0;
    for (int i = 1; i < n; i++) {
        int dashed = w->now >= 0 && i > w->now;     /* forecast after now */
        seg(xs[i - 1], ys[i - 1], xs[i], ys[i], BLACK, 3, dashed, &phase);
    }
    for (int i = 0; i < n; i++)
        disc(xs[i], ys[i], i == w->now ? 5 : 3, BLACK);

    int sw = slot > 8 ? slot : 8;
    if (ins > PLOT_IN && use_font(f_r20, BLACK))
        for (int i = 0; i < n && i < w->n_marks; i++) {
            if (!w->marks[i][0])
                continue;
            int ty = ys[i] - 7 - fh;                 /* above the point */
            if (ty < c.y + 1)
                ty = ys[i] + 7;                      /* no room: below */
            if (ty + fh > c.y + c.h - 1)
                ty = c.y + c.h - 1 - fh;
            DrawTextRect(xs[i] - sw / 2, ty, sw, fh, w->marks[i],
                         ALIGN_CENTER | VALIGN_MIDDLE | DOTS);
        }

    if (lab.h > 0 && use_font(f_r20, BLACK))
        for (int i = 0; i < n && i < w->n_labels; i++)
            if (w->labels[i][0])
                DrawTextRect(xs[i] - sw / 2, lab.y, sw, lab.h, w->labels[i],
                             ALIGN_CENTER | VALIGN_MIDDLE | DOTS);
}

static void weather_body(const widget_t *w, rect r, int top, int fg)
{
    int bot = detail_row(w, r, fg);
    int fh_t = font_h(f_title), fh_r = font_h(f_r24);
    int row_h = (fh_t > fh_r ? fh_t : fh_r) + 6;
    wx_layout L;
    chart_weather_layout(r.x + PAD, top, r.w - 2 * PAD, bot - top, w->n_facts, row_h, &L);

    if (L.icon.w > 0)
        weather_icon(w, L.icon);

    if (L.temp.w > 0) {
        ifont *fonts[N_VAL_FONTS + 1] = { f_big };
        for (int i = 0; i < N_VAL_FONTS; i++)
            fonts[i + 1] = f_val[i];
        value_block_f(fonts, N_VAL_FONTS + 1, w->value[0] ? w->value : "--", w->unit,
                      L.temp.x, L.temp.w, L.temp.y, L.temp.h, fg, L.temp.y + L.temp.h);
    }
    if (L.cond.w > 0 && w->condition[0])
        text_center(f_val[3], fg, L.cond.x, L.cond.y, L.cond.w, L.cond.h, w->condition);

    if (L.facts.w > 0)
        weather_facts(w, L.facts, L.fact_rows, L.fact_cols, row_h, fg);

    if (L.chart.w > 0)
        weather_chart(w, L.chart, L.labels);
}

/* ---- map ------------------------------------------------------------- */

/* Rows of the cached image as runs of equal gray, cut to r. */
static void image_runs(rect r)
{
    int w = img.w < r.w ? img.w : r.w, h = img.h < r.h ? img.h : r.h;
    for (int y = 0; y < h; y++) {
        const unsigned char *row = img.bm ? img.bm->data + (size_t)y * img.bm->scanline
                                          : img.px + (size_t)y * img.w;
        int x0 = 0;
        for (int x = 1; x <= w; x++)
            if (x == w || row[x] != row[x0]) {
                if (row[x0] != 0xFF)            /* the area is already white */
                    DrawLine(r.x + x0, r.y + y, r.x + x - 1, r.y + y, row[x0] * 0x010101);
                x0 = x;
            }
    }
}

/* 1 when w is drawn as the cached image: an img_main map (the first valid
 * map of its page, see state_find_image_on_page) of the image's size that
 * the image was downloaded for (same img_owner: it keeps the old image
 * while a new src downloads) or that has the same src (the same pixels,
 * protocol.md `### map`). A map on another page with another src shows
 * "loading map" until its own image is taken. */
static int map_shows_image(const widget_t *w)
{
    return w->kind == W_MAP && w->img_main && w->src[0] && (img.bm || img.px) &&
           img.w == w->img_w && img.h == w->img_h &&
           (strcmp(img.owner, w->img_owner) == 0 || strcmp(img.src, w->src) == 0);
}

/* A map_shows_image widget: the image at the top-left of r, white around
 * it, no frame or shadow; the badge when the status is not ok. Returns 0
 * (nothing drawn) for any other widget. */
static int map_draw(const widget_t *w, rect r)
{
    if (!map_shows_image(w))
        return 0;
    FillArea(r.x, r.y, r.w, r.h, WHITE);
    if (img.bm && img.w <= r.w && img.h <= r.h)
        DrawBitmap(r.x, r.y, img.bm);
    else
        image_runs(r);
    if (w->status != ST_OK)
        badge_draw(w, r, 1);
    img.body_shown = 0;
    img.drawn_gen = img.gen;
    return 1;
}

int widgets_map_same_look(const widget_t *a, const widget_t *b)
{
    if (!map_shows_image(a) || !map_shows_image(b))
        return 0;
    /* a with b's src and replay fields: the rest must be byte-equal (calloc
     * rule). The replay fields are not drawn; a src change waits for the
     * new image. */
    widget_t t;
    memcpy(&t, a, sizeof t);
    memcpy(t.src, b->src, sizeof t.src);
    memcpy(t.replay_src, b->replay_src, sizeof t.replay_src);
    t.replay_frame_ms = b->replay_frame_ms;
    t.replay_hold_ms = b->replay_hold_ms;
    return widget_equal(&t, b);
}

int widgets_map_shows_image(const widget_t *w)
{
    return w && map_shows_image(w);
}

/* ---- replay ---------------------------------------------------------- */

/* The frame being played: cur (unpacked now) and prev (on the screen),
 * w*h bytes each, and an 8 bpp bitmap holding cur for DrawBitmap (NULL:
 * drawn as runs). */
static struct {
    ibitmap *bm;
    unsigned char *cur, *prev;
    int w, h;
    int have_prev;
} rep;

void widgets_replay_end(void)
{
    free(rep.bm);
    free(rep.cur);
    free(rep.prev);
    memset(&rep, 0, sizeof rep);
}

void widgets_touch_image(void)
{
    img.gen++;
}

/* The box x,y,bw,bh of px (row stride `stride`) as runs of equal gray at
 * (ox, oy); white is drawn too (the area is not cleared). */
static void px_runs(const unsigned char *px, int stride, int x, int y, int bw, int bh,
                    int ox, int oy)
{
    for (int j = y; j < y + bh; j++) {
        const unsigned char *row = px + (size_t)j * stride;
        int x0 = x;
        for (int i = x + 1; i <= x + bw; i++)
            if (i == x + bw || row[i] != row[x0]) {
                DrawLine(ox + x0, oy + j, ox + i - 1, oy + j, row[x0] * 0x010101);
                x0 = i;
            }
    }
}

int widgets_replay_draw(const pbm_replay *r, int i, rect at, int *dx, int *dy, int *dw, int *dh)
{
    if (!r || !r->data || i < 0 || i >= r->n || !img_dims_ok(r->w, r->h) || at.w <= 0 ||
        at.h <= 0)
        return 0;
    if (rep.cur && (rep.w != r->w || rep.h != r->h))
        widgets_replay_end();
    if (!rep.cur) {
        size_t n = (size_t)r->w * (size_t)r->h;
        rep.cur = malloc(n);
        rep.prev = malloc(n);
        if (!rep.cur || !rep.prev) {
            LOGW("replay: out of memory for %dx%d frames", r->w, r->h);
            widgets_replay_end();
            return 0;
        }
        rep.w = r->w;
        rep.h = r->h;
        int path;
        rep.bm = bitmap8_new(r->w, r->h, &path);
        static const char *const names[] = { "NewBitmap8", "ibitmap by hand",
                                             "line runs (out of memory)" };
        LOGI("replay: %dx%d frames drawn with %s", r->w, r->h, names[path]);
    }
    replay_unpack(r, i, rep.cur, r->w);

    /* compare with the frame on the screen: the previous one, or for the
     * first the still image when it has the same size and stride and is the
     * one on the screen (a still that arrived while the replay loaded was
     * not drawn: render() waits for the replay, so push the whole frame) */
    const unsigned char *ref = NULL;
    if (rep.have_prev)
        ref = rep.prev;
    else if (img.drawn_gen == img.gen && img.w == r->w && img.h == r->h) {
        if (img.bm && img.bm->scanline == r->w)
            ref = img.bm->data;
        else if (!img.bm && img.px)
            ref = img.px;
    }
    int x = 0, y = 0, bw = r->w, bh = r->h;
    int changed = ref ? replay_diff_bbox(ref, rep.cur, r->w, r->h, r->w, &x, &y, &bw, &bh) : 1;
    /* cut to the widget rect (the frame is drawn at its top-left) */
    if (changed) {
        if (x + bw > at.w)
            bw = at.w - x;
        if (y + bh > at.h)
            bh = at.h - y;
        changed = bw > 0 && bh > 0;
    }
    if (changed) {
        if (rep.bm && r->w <= at.w && r->h <= at.h) {
            for (int j = 0; j < r->h; j++)
                memcpy(rep.bm->data + (size_t)j * rep.bm->scanline,
                       rep.cur + (size_t)j * r->w, (size_t)r->w);
            DrawBitmap(at.x, at.y, rep.bm);
        } else {
            px_runs(rep.cur, r->w, x, y, bw, bh, at.x, at.y);
        }
    }
    unsigned char *t = rep.prev;   /* cur is on the screen now */
    rep.prev = rep.cur;
    rep.cur = t;
    rep.have_prev = 1;
    if (!changed)
        return 0;
    *dx = at.x + x;
    *dy = at.y + y;
    *dw = bw;
    *dh = bh;
    return 1;
}

static void map_body(const widget_t *w, rect r, int top)
{
    const char *msg;
    if (!w->src[0])
        msg = "no image yet";
    else if (!img_dims_ok(w->img_w, w->img_h))
        msg = w->img_w > 0 && w->img_h > 0 ? "image too large" : "no image size";
    else if (!w->img_main)
        msg = "one map only";   /* only the first valid map of a page gets the image */
    else {
        msg = img.err[0] ? img.err : "loading map";
        img.body_shown = 1;
    }
    text_center(f_r20, muted_color(w), r.x + PAD, top, r.w - 2 * PAD,
                r.y + r.h - PAD - top, msg);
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
    if (w->kind == W_MAP && map_draw(w, r))
        return;
    int fg;
    int top = widget_frame(w, r, &fg);
    switch (w->kind) {
    case W_TILE:  tile_body(w, r, top, fg); break;
    case W_LINE:  line_body(w, r, top, fg); break;
    case W_BAR:   bar_body(w, r, top, fg); break;
    case W_DONUT: donut_body(w, r, top, fg); break;
    case W_WEATHER: weather_body(w, r, top, fg); break;
    case W_MAP:   map_body(w, r, top); break;
    case W_OTHER:
    default:      placeholder_body(w, r, top); break;
    }
}
