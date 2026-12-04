/* ui.c: dashboard rendering with InkView. UI thread only. */
#include <inkview.h>

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "layout.h"
#include "log.h"
#include "ui.h"
#include "uipolicy.h"
#include "widgets.h"

#define HDR_H    UI_HEADER_H
#define HDR_TEXT_Y     3   /* the text band: y 3..43, above the rule */
#define HDR_TEXT_H     40
#define HDR_SEP        20  /* between title, error and info */
#define HDR_TITLE_MIN  240 /* the info shortens before the title goes below this */
#define HDR_ERR_MIN    60  /* narrower than this: no error text */
#define FTR_H    36
#define C_MUTED       0x555555   /* header error text */
#define C_MUTED_INV   0xAAAAAA   /* the same on the inverted (stale) header */

#define FONT_B   "LiberationSans-Bold"
#define FONT_R   "LiberationSans"

static ifont *f_hdr;          /* bold 28: header title */
static ifont *f_title;        /* bold 24: replay message */
static ifont *f_r24;          /* header info and error */
static ifont *f_r20;          /* detail, footer */

/* refresh state */
static int full_every;
static int partials;
static int first = 1;
static int prev_has_state;
static int prev_shown;
static widget_t prev_w[LAYOUT_MAX_SHOWN];     /* memcpy'd, so widget_equal can memcmp */
static rect prev_rects[LAYOUT_MAX_SHOWN];
static char prev_page_id[65];
static char prev_hdr[800], prev_ftr[64];
static char prev_bat[16];                    /* battery text on the screen */
static int prev_bat_pct = -1, prev_bat_chg;
static unsigned prev_img_gen;                 /* widgets_image_gen() of the last push */

/* replay */
#define MSG_H      56                            /* message box height */
#define MSG_SIDE   40                            /* message box inset left/right */
#define MSG_BOTTOM 48                            /* ... and its gap to the image bottom */
static rect msg_box;                             /* the message box on the screen */
static int msg_on;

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

void ui_init(const pbm_config *cfg)
{
    f_hdr   = open_font(FONT_B, DEFAULTFONTB, 28);
    f_title = open_font(FONT_B, DEFAULTFONTB, 24);
    f_r24 = open_font(FONT_R, DEFAULTFONT, 24);
    f_r20 = open_font(FONT_R, DEFAULTFONT, 20);

    full_every = cfg ? cfg->full_refresh_every : 0;
    partials = 0;
    first = 1;
    prev_has_state = 0;
    prev_shown = 0;
    prev_page_id[0] = prev_hdr[0] = prev_ftr[0] = prev_bat[0] = '\0';
    prev_bat_pct = -1;
    prev_bat_chg = 0;
    widgets_init();
}

void ui_close(void)
{
    widgets_close();
    ifont **all[] = { &f_hdr, &f_title, &f_r24, &f_r20 };
    for (unsigned i = 0; i < sizeof all / sizeof all[0]; i++) {
        if (*all[i])
            CloseFont(*all[i]);
        *all[i] = NULL;
    }
    first = 1;
}

/* ---- header ---------------------------------------------------------- */

static const char *conn_label(const ui_status *s, char *buf, size_t n)
{
    char per[16];
    ui_period_label(s->poll_interval, per, sizeof per);
    switch (s->conn) {
    case CONN_LIVE:
        snprintf(buf, n, "POLL %s", per);
        return buf;
    case CONN_CONNECTING:
        /* The worker stays LIVE between good polls; it is CONNECTING again
         * only after a failure. Once data has arrived keep "POLL Ns" so the
         * retry does not repaint the header twice. */
        if (s->last_ok_wall) {
            snprintf(buf, n, "POLL %s", per);
            return buf;
        }
        return "CONNECTING";
    case CONN_STARTING: return "CONNECTING";
    case CONN_WAIT_NET: return "NO WIFI";
    case CONN_RETRY:    return "RETRY";
    case CONN_STOPPED:  return "STOPPED";
    }
    return "";
}

typedef struct {
    const char *title;
    char conn[64];      /* "POLL 5m", "STALE  POLL 5m", "NO WIFI" ... */
    char when[32];      /* "Updated 12:34:56" / "Not updated yet" */
    char when_s[16];    /* the same, short: "Upd 12:34:56" / "Upd --" */
    char when_xs[16];   /* the shortest: "12:34" / "--:--" */
    char err[256];
    char pages[24];     /* "2/3" */
    char bat[16];       /* "BAT 87%" */
    int stale;
} header_t;

static void header_build(header_t *h, const dash_state *st, const page_t *pg, int page,
                         const ui_status *s)
{
    char lbl[32];
    const char *c = conn_label(s, lbl, sizeof lbl);

    if (pg && pg->title[0])
        h->title = pg->title;
    else
        h->title = (st && st->title[0]) ? st->title : "pbmonitor";

    h->pages[0] = h->bat[0] = '\0';
    if (st && st->n_pages > 1)
        snprintf(h->pages, sizeof h->pages, "%d/%d", page + 1, st->n_pages);
    if (s->battery >= 0)
        snprintf(h->bat, sizeof h->bat, "%s %d%%", s->charging ? "CHG" : "BAT", s->battery);

    h->stale = s->stale;
    if (s->stale)
        snprintf(h->conn, sizeof h->conn, "STALE  %s", c);
    else
        snprintf(h->conn, sizeof h->conn, "%s", c);

    /* the last change of the shown page, not the last check: a check that
     * changes nothing must not change the header */
    snprintf(h->when, sizeof h->when, "Not updated yet");
    snprintf(h->when_s, sizeof h->when_s, "Upd --");
    snprintf(h->when_xs, sizeof h->when_xs, "--:--");
    if (s->changed_wall) {
        struct tm tm;
        time_t t = s->changed_wall;
        if (localtime_r(&t, &tm)) {
            strftime(h->when, sizeof h->when, "Updated %H:%M:%S", &tm);
            strftime(h->when_s, sizeof h->when_s, "Upd %H:%M:%S", &tm);
            strftime(h->when_xs, sizeof h->when_xs, "%H:%M", &tm);
        }
    }
    snprintf(h->err, sizeof h->err, "%s", s->err ? s->err : "");
}

/* Everything in the header but the battery (see ui_batt_redraw_due). */
static void header_key(const header_t *h, char *buf, size_t n)
{
    snprintf(buf, n, "%d|%s|%s|%s|%s|%s|%d", h->stale, h->title, h->conn, h->when, h->err,
             h->pages, h->bat[0] != 0);
}

/* The right part: "Updated 12:34:56   POLL 5m   2/3   BAT 87%". */
static void header_info(const header_t *h, const char *when, char *buf, size_t n)
{
    const char *part[4] = { when, h->conn, h->pages, h->bat };
    size_t len = 0;
    buf[0] = '\0';
    for (int i = 0; i < 4; i++) {
        if (!part[i][0])
            continue;
        int k = snprintf(buf + len, n - len, "%s%s", len ? "   " : "", part[i]);
        if (k < 0 || (size_t)k >= n - len)
            break;
        len += (size_t)k;
    }
}

/* One line: the title on the left, the info on the right, an error (muted)
 * in what is left between them. The title keeps at least HDR_TITLE_MIN px
 * (or its own width): the info drops "Updated" to "Upd", then to "HH:MM". */
static void header_draw(const header_t *h, int sw)
{
    int bg = h->stale ? BLACK : WHITE, fg = h->stale ? WHITE : BLACK;
    FillArea(0, 0, sw, HDR_H, bg);

    int avail = sw - 2 * LAYOUT_MARGIN;
    int tw = 0;
    if (use_font(f_hdr, fg)) {
        tw = StringWidth(h->title);
        if (tw > avail)
            tw = avail;
    }
    int tmin = tw < HDR_TITLE_MIN ? tw : HDR_TITLE_MIN;

    char info[160];
    int iw = 0;
    if (use_font(f_r24, fg)) {
        const char *whens[] = { h->when, h->when_s, h->when_xs };
        for (int i = 0; i < 3; i++) {
            header_info(h, whens[i], info, sizeof info);
            iw = StringWidth(info);
            if (iw <= avail - tmin - HDR_SEP)
                break;
        }
        if (iw > avail - tmin - HDR_SEP)
            iw = avail - tmin - HDR_SEP;
        if (iw > 0)
            DrawTextRect(sw - LAYOUT_MARGIN - iw, HDR_TEXT_Y, iw, HDR_TEXT_H, info,
                         ALIGN_RIGHT | VALIGN_MIDDLE | DOTS);
        else
            iw = 0;
    }

    int lw = avail - (iw ? iw + HDR_SEP : 0);
    if (tw > lw)
        tw = lw;
    if (tw > 0 && use_font(f_hdr, fg))
        DrawTextRect(LAYOUT_MARGIN, HDR_TEXT_Y, tw, HDR_TEXT_H, h->title,
                     ALIGN_LEFT | VALIGN_MIDDLE | DOTS);

    int ew = lw - tw - HDR_SEP;
    if (h->err[0] && ew >= HDR_ERR_MIN && use_font(f_r24, h->stale ? C_MUTED_INV : C_MUTED))
        DrawTextRect(LAYOUT_MARGIN + tw + HDR_SEP, HDR_TEXT_Y, ew, HDR_TEXT_H, h->err,
                     ALIGN_LEFT | VALIGN_MIDDLE | DOTS);

    FillArea(0, HDR_H - 2, sw, 2, BLACK);
}

/* ---- replay ---------------------------------------------------------- */

int ui_image_rect(const widget_t **w, rect *out)
{
    if (first)
        return 0;
    for (int i = 0; i < prev_shown; i++)
        if (prev_w[i].kind == W_MAP && prev_w[i].img_main && widgets_map_shows_image(&prev_w[i])) {
            if (w)
                *w = &prev_w[i];
            if (out)
                *out = prev_rects[i];
            return 1;
        }
    return 0;
}

/* The part of cell r the w x h image covers (drawn at its top-left). */
static rect image_box(rect r, int w, int h)
{
    rect b = r;
    if (w < b.w)
        b.w = w;
    if (h < b.h)
        b.h = h;
    return b;
}

void ui_replay_frame(const pbm_replay *r, int i)
{
    const widget_t *w;
    rect at;
    if (!r || !ui_image_rect(&w, &at))
        return;
    int x0 = 0, y0 = 0, bw = 0, bh = 0;
    int ch = widgets_replay_draw(r, i, at, &x0, &y0, &bw, &bh);
    int x1 = x0 + bw, y1 = y0 + bh;
#define BOX_ADD(B) do { \
        if (!ch) { x0 = (B).x; y0 = (B).y; x1 = (B).x + (B).w; y1 = (B).y + (B).h; ch = 1; } \
        else { \
            if ((B).x < x0) x0 = (B).x; \
            if ((B).y < y0) y0 = (B).y; \
            if ((B).x + (B).w > x1) x1 = (B).x + (B).w; \
            if ((B).y + (B).h > y1) y1 = (B).y + (B).h; \
        } \
    } while (0)
    if (msg_on) {
        BOX_ADD(msg_box);   /* the frame was drawn over it in the buffer */
        msg_on = 0;
    }
    if (i == 0 && w->status != ST_OK) {
        rect ib = image_box(at, r->w, r->h);
        BOX_ADD(ib);        /* the badge goes away */
    }
#undef BOX_ADD
    if (!ch) {
        LOGI("replay: frame %d/%d unchanged, no update", i + 1, r->n);
        return;
    }
    double t = mono_now();
    PartialUpdate(x0, y0, x1 - x0, y1 - y0);
    LOGI("replay: frame %d/%d box %d,%d %dx%d, PartialUpdate %.0f ms", i + 1, r->n, x0, y0,
         x1 - x0, y1 - y0, (mono_now() - t) * 1000.0);
}

void ui_replay_message(const char *msg)
{
    const widget_t *w;
    rect r;
    if (!msg || !ui_image_rect(&w, &r))
        return;
    rect ib = image_box(r, w->img_w, w->img_h);
    rect b;
    b.w = ib.w - 2 * MSG_SIDE;
    if (b.w < 120)
        b.w = ib.w;
    b.h = MSG_H < ib.h ? MSG_H : ib.h;
    b.x = ib.x + (ib.w - b.w) / 2;
    b.y = ib.y + ib.h - b.h - MSG_BOTTOM;
    if (b.y < ib.y)
        b.y = ib.y;
    FillArea(b.x, b.y, b.w, b.h, WHITE);
    DrawRect(b.x, b.y, b.w, b.h, BLACK);
    DrawRect(b.x + 1, b.y + 1, b.w - 2, b.h - 2, BLACK);
    if (use_font(f_title, BLACK))
        DrawTextRect(b.x + 12, b.y, b.w - 24, b.h, msg, ALIGN_CENTER | VALIGN_MIDDLE | DOTS);
    PartialUpdate(b.x, b.y, b.w, b.h);
    msg_box = b;
    msg_on = 1;
    LOGI("replay: message '%s'", msg);
}

void ui_replay_reset(void)
{
    msg_on = 0;
}

/* ---- frame ----------------------------------------------------------- */

void ui_render(const dash_state *st, const ui_status *s, int force_full)
{
    static const ui_status none = { CONN_STARTING, 0, 0, 0, 0, NULL, 0, -1, 0 };
    if (!s)
        s = &none;

    int sw = ScreenWidth(), sh = ScreenHeight();
    int page = 0;
    const page_t *pg = NULL;
    if (st && st->n_pages > 0) {
        page = s->page;
        if (page > st->n_pages - 1)
            page = st->n_pages - 1;
        if (page < 0)
            page = 0;
        pg = &st->pages[page];
    }

    int total = pg && pg->widgets && pg->n_widgets > 0 ? pg->n_widgets : 0;
    if (total > PBM_MAX_WIDGETS)
        total = PBM_MAX_WIDGETS;
    layout_span sp[PBM_MAX_WIDGETS];
    for (int i = 0; i < total; i++) {
        sp[i].w = pg->widgets[i].w;
        sp[i].h = pg->widgets[i].h;
    }
    /* The footer strip is reserved only when it has "+N more" to show;
     * otherwise the widgets use the screen down to the bottom margin. The
     * footer height changes cell sizes, not how many widgets fit. */
    int all = pg && pg->n_widgets_total > total ? pg->n_widgets_total : total;
    int ftr_h = all > total ? FTR_H : 0;
    rect rects[LAYOUT_MAX_SHOWN];
    int shown = 0;
    for (;;) {
        shown = total ? layout_flow(sw, sh, HDR_H, ftr_h, pg->cols, pg->rows, sp, total,
                                    rects, LAYOUT_MAX_SHOWN)
                      : 0;
        if (shown < 0)
            shown = 0;
        if (shown > LAYOUT_MAX_SHOWN)
            shown = LAYOUT_MAX_SHOWN;
        if (ftr_h || all <= shown)
            break;
        ftr_h = FTR_H;                            /* overflow: make room for "+N more" */
    }

    header_t hdr;
    char hkey[sizeof prev_hdr], fkey[sizeof prev_ftr] = "";
    header_build(&hdr, st, pg, page, s);
    header_key(&hdr, hkey, sizeof hkey);
    if (all > shown)
        snprintf(fkey, sizeof fkey, "+%d more", all - shown);

    /* what changed since the last pushed frame */
    int has_state = st != NULL;
    const char *page_id = pg ? pg->id : "";
    int layout_changed = first || has_state != prev_has_state
                      || shown != prev_shown
                      || strcmp(page_id, prev_page_id) != 0
                      || (shown && memcmp(prev_rects, rects, shown * sizeof(rect)) != 0);
    for (int i = 0; !layout_changed && i < shown; i++)
        if (strcmp(prev_w[i].id, pg->widgets[i].id) != 0)
            layout_changed = 1;

    /* Bounding box of everything that changed: one PartialUpdate, no flash
     * however many widgets changed. */
    int nchanged = 0, bx0 = sw, by0 = sh, bx1 = 0, by1 = 0;
#define BBOX_ADD(X, Y, W, H) do { \
        if ((X) < bx0) bx0 = (X); \
        if ((Y) < by0) by0 = (Y); \
        if ((X) + (W) > bx1) bx1 = (X) + (W); \
        if ((Y) + (H) > by1) by1 = (Y) + (H); \
    } while (0)
    unsigned img_gen = widgets_image_gen();
    if (!layout_changed)
        for (int i = 0; i < shown; i++)
            if ((pg->widgets[i].kind == W_MAP && img_gen != prev_img_gen) ||
                (!widget_equal(&prev_w[i], &pg->widgets[i]) &&
                 !widgets_map_same_look(&prev_w[i], &pg->widgets[i]))) {
                BBOX_ADD(rects[i].x, rects[i].y, rects[i].w + WIDGET_SHADOW,
                         rects[i].h + WIDGET_SHADOW);
                nchanged++;
            }
    int hdr_changed = strcmp(hkey, prev_hdr) != 0 ||
                      ui_batt_redraw_due(prev_bat_pct, prev_bat_chg, s->battery, s->charging);
    int ftr_changed = strcmp(fkey, prev_ftr) != 0;
    /* a small battery change rides along with any other update */
    if (!hdr_changed && (nchanged || ftr_changed) && strcmp(hdr.bat, prev_bat) != 0)
        hdr_changed = 1;
    if (hdr_changed)
        BBOX_ADD(0, 0, sw, HDR_H);
    if (ftr_changed)
        BBOX_ADD(0, sh - FTR_H, sw, FTR_H);       /* also clears an old footer */
#undef BBOX_ADD
    if (bx1 > sw)
        bx1 = sw;
    if (by1 > sh)
        by1 = sh;

    /* FullUpdate only for: the first frame, force_full, a page or layout
     * change, and every full_refresh_every partials. */
    int full = force_full || layout_changed;
    if (!full && !nchanged && !hdr_changed && !ftr_changed)
        return;                                   /* nothing to do: no flash */
    if (!full && full_every > 0 && partials >= full_every)
        full = 1;

    /* draw the whole frame into the buffer */
    ClearScreen();
    header_draw(&hdr, sw);
    for (int i = 0; i < shown; i++)
        widget_draw(&pg->widgets[i], rects[i]);
    if (!shown && use_font(f_r24, DGRAY))
        DrawTextRect(LAYOUT_MARGIN, HDR_H + LAYOUT_MARGIN, sw - 2 * LAYOUT_MARGIN,
                     sh - HDR_H - ftr_h - 2 * LAYOUT_MARGIN,
                     st ? "No widgets" : "Waiting for data\xE2\x80\xA6",
                     ALIGN_CENTER | VALIGN_MIDDLE | DOTS);
    if (fkey[0] && use_font(f_r20, BLACK))
        DrawTextRect(LAYOUT_MARGIN, sh - FTR_H, sw - 2 * LAYOUT_MARGIN, FTR_H, fkey,
                     ALIGN_RIGHT | VALIGN_MIDDLE | DOTS);

    /* push: only FullUpdate / PartialUpdate (gray waveforms; see plan-v2) */
    if (full) {
        FullUpdate();
        partials = 0;
    } else {
        PartialUpdate(bx0, by0, bx1 - bx0, by1 - by0);
        partials++;
    }

    /* remember what is on screen */
    first = 0;
    prev_has_state = has_state;
    prev_shown = shown;
    snprintf(prev_page_id, sizeof prev_page_id, "%s", page_id);
    for (int i = 0; i < shown; i++)
        memcpy(&prev_w[i], &pg->widgets[i], sizeof(widget_t));
    if (shown)
        memcpy(prev_rects, rects, shown * sizeof(rect));
    snprintf(prev_hdr, sizeof prev_hdr, "%s", hkey);
    snprintf(prev_ftr, sizeof prev_ftr, "%s", fkey);
    /* the whole frame was drawn, so the battery on the panel is the new one
     * wherever the header was pushed; a partial without the header cannot
     * happen with a changed battery text (see above) */
    snprintf(prev_bat, sizeof prev_bat, "%s", hdr.bat);
    prev_bat_pct = s->battery;
    prev_bat_chg = s->charging;
    prev_img_gen = img_gen;
}
