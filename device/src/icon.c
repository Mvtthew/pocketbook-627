/* icon.c: see icon.h. Icons are designed on a 0..100 grid and scaled to the
 * box; every design keeps at least 2 units of margin. */
#include "icon.h"

#include <math.h>
#include <string.h>

#define IC_BLACK  0x000000
#define IC_DARK   0x555555
#define IC_MOON   0x999999
#define IC_RAINC  0xAAAAAA   /* rain / sleet cloud */
#define IC_BACK   0xBBBBBB   /* the back cloud of "cloudy" */
#define IC_SUN    0xCCCCCC
#define IC_CLOUD  0xEEEEEE
#define IC_WHITE  0xFFFFFF
#define IC_THUNC  0x777777   /* thunder cloud */

#define IC_OUTLINE 3.0f      /* outline width in units */

typedef struct {
    icon_shape *out;
    int max, n;
    int x, y;
    float s;   /* pixels per unit */
} ib;

static int px(const ib *b, float v) { return (int)(v * b->s + 0.5f); }

static void put(ib *b, icon_shape sh)
{
    if (b->n < b->max)
        b->out[b->n] = sh;
    b->n++;
}

static int outline(const ib *b)
{
    int o = px(b, IC_OUTLINE);
    return o < 1 ? 1 : o;
}

/* Disc of radius r px at unit centre (cx, cy). */
static void disc_px(ib *b, float cx, float cy, int r, int color)
{
    icon_shape sh = { SH_DISC, b->x + px(b, cx), b->y + px(b, cy), 0, 0,
                      r < 0 ? 0 : r, 0, color };
    put(b, sh);
}

static void line(ib *b, float x0, float y0, float x1, float y1, float t, int color)
{
    int th = px(b, t);
    icon_shape sh = { SH_LINE, b->x + px(b, x0), b->y + px(b, y0),
                      b->x + px(b, x1), b->y + px(b, y1), 0, th < 1 ? 1 : th, color };
    put(b, sh);
}

/* Rect from unit corners, the bottom moved up by `up` px. */
static void rect_px(ib *b, float x0, float y0, float x1, float y1, int up, int color)
{
    int ya = b->y + px(b, y0), yb = b->y + px(b, y1) - up;
    if (yb < ya) yb = ya;
    icon_shape sh = { SH_RECT, b->x + px(b, x0), ya, b->x + px(b, x1), yb, 0, 0, color };
    put(b, sh);
}

/* Cloud with its left edge at unit L and its flat bottom at unit B,
 * 60k wide and 42k tall: a black silhouette, then the same shapes shrunk by
 * the outline width in `fill`. */
static void cloud(ib *b, float L, float B, float k, int fill)
{
    const float d[3][3] = {
        { L + 14 * k, B - 14 * k, 14 * k },
        { L + 32 * k, B - 22 * k, 20 * k },
        { L + 47 * k, B - 13 * k, 13 * k },
    };
    int o = outline(b);
    for (int pass = 0; pass < 2; pass++) {
        int c = pass ? fill : IC_BLACK, in = pass ? o : 0;
        for (int i = 0; i < 3; i++)
            disc_px(b, d[i][0], d[i][1], px(b, d[i][2]) - in, c);
        rect_px(b, L + 14 * k, B - 20 * k, L + 47 * k, B, in, c);
    }
}

static void sun(ib *b, float cx, float cy, float r, float ray_in, float ray_out, float t)
{
    for (int i = 0; i < 8; i++) {
        float a = (float)i * 0.78539816f;
        float c = cosf(a), s = sinf(a);
        line(b, cx + c * ray_in, cy + s * ray_in, cx + c * ray_out, cy + s * ray_out,
             t, IC_BLACK);
    }
    int rp = px(b, r);
    disc_px(b, cx, cy, rp, IC_BLACK);
    disc_px(b, cx, cy, rp - outline(b), IC_SUN);
}

/* Crescent: an outlined gray disc with a white disc cut out at the upper
 * right. */
static void moon(ib *b, float cx, float cy, float r)
{
    int rp = px(b, r);
    disc_px(b, cx, cy, rp, IC_BLACK);
    disc_px(b, cx, cy, rp - outline(b), IC_MOON);
    disc_px(b, cx + 0.45f * r, cy - 0.35f * r, px(b, 0.8f * r), IC_WHITE);
}

/* Star of n lines through (cx, cy) with arm length r: n = 2 is a plus,
 * n = 3 a snow flake. */
static void star(ib *b, float cx, float cy, float r, float t, int n)
{
    for (int i = 0; i < n; i++) {
        float a = 1.57079633f + (float)i * 3.14159265f / (float)n;
        float c = cosf(a) * r, s = sinf(a) * r;
        line(b, cx - c, cy - s, cx + c, cy + s, t, IC_BLACK);
    }
}

/* The cloud above rain, snow and the like: 12..87 wide, 5..58 tall. */
static void wet_cloud(ib *b, int fill) { cloud(b, 12, 58, 1.25f, fill); }

int icon_shapes(const char *icon, int night, int x, int y, int size,
                icon_shape *out, int max)
{
    if (!icon || !icon[0] || !out || max <= 0 || size < ICON_MIN_SIZE)
        return 0;
    ib b = { out, max, 0, x, y, (float)(size - 1) / 100.0f };

    if (!strcmp(icon, "clear")) {
        if (night) {
            moon(&b, 46, 54, 34);
            star(&b, 84, 20, 7, 3, 2);
            star(&b, 82, 80, 5, 3, 2);
        } else {
            sun(&b, 50, 50, 22, 29, 45, 6);
        }
    } else if (!strcmp(icon, "partly")) {
        if (night)
            moon(&b, 34, 36, 26);
        else
            sun(&b, 36, 36, 15, 21, 30, 5);
        cloud(&b, 28, 88, 1.15f, IC_CLOUD);
    } else if (!strcmp(icon, "cloudy")) {
        cloud(&b, 36, 52, 0.95f, IC_BACK);
        cloud(&b, 6, 90, 1.25f, IC_CLOUD);
    } else if (!strcmp(icon, "fog")) {
        wet_cloud(&b, IC_CLOUD);
        line(&b, 18, 70, 80, 70, 5, IC_DARK);
        line(&b, 12, 81, 74, 81, 5, IC_DARK);
        line(&b, 26, 92, 88, 92, 5, IC_DARK);
    } else if (!strcmp(icon, "drizzle")) {
        wet_cloud(&b, IC_CLOUD);
        line(&b, 32, 67, 28, 80, 4, IC_BLACK);
        line(&b, 52, 77, 48, 90, 4, IC_BLACK);
        line(&b, 72, 67, 68, 80, 4, IC_BLACK);
    } else if (!strcmp(icon, "rain")) {
        wet_cloud(&b, IC_RAINC);
        for (int i = 0; i < 4; i++) {
            float lx = 28 + 16 * (float)i;
            line(&b, lx, 67, lx - 8, 91, 6, IC_BLACK);
        }
    } else if (!strcmp(icon, "sleet")) {
        wet_cloud(&b, IC_RAINC);
        line(&b, 28, 67, 22, 89, 5, IC_BLACK);
        star(&b, 44, 81, 8, 4, 3);
        line(&b, 64, 67, 58, 89, 5, IC_BLACK);
        star(&b, 80, 81, 8, 4, 3);
    } else if (!strcmp(icon, "snow")) {
        wet_cloud(&b, IC_CLOUD);
        star(&b, 28, 76, 9, 4, 3);
        star(&b, 52, 87, 9, 4, 3);
        star(&b, 76, 76, 9, 4, 3);
    } else if (!strcmp(icon, "thunder")) {
        wet_cloud(&b, IC_THUNC);
        line(&b, 58, 61, 38, 79, 7, IC_BLACK);
        line(&b, 38, 79, 60, 79, 7, IC_BLACK);
        line(&b, 60, 79, 42, 95, 7, IC_BLACK);
    } else {
        return 0;
    }
    return b.n < max ? b.n : max;
}
