/* test_icon.c: weather icon shapes (host only). */
#include <stdlib.h>
#include <string.h>

#include "icon.h"
#include "testutil.h"

static const char *const icons[] = {
    "clear", "partly", "cloudy", "fog", "drizzle", "rain", "sleet", "snow", "thunder"
};
#define N_ICONS ((int)(sizeof icons / sizeof icons[0]))

/* Every pixel a shape can touch lies in the box; grays are panel levels. */
static int shape_ok(const icon_shape *s, int x, int y, int size)
{
    int x1 = x + size - 1, y1 = y + size - 1;
    int c = s->color;
    if (c < 0 || c > 0xFFFFFF || c % 0x111111 != 0)
        return 0;
    switch (s->k) {
    case SH_DISC:
        return s->r >= 0 && s->x0 - s->r >= x && s->x0 + s->r <= x1 &&
               s->y0 - s->r >= y && s->y0 + s->r <= y1;
    case SH_LINE: {
        if (s->thick < 1)
            return 0;
        int lo = -(s->thick - 1) / 2, hi = s->thick / 2;
        int horiz = abs(s->x1 - s->x0) >= abs(s->y1 - s->y0);
        int ax = horiz ? 0 : lo, bx = horiz ? 0 : hi;
        int ay = horiz ? lo : 0, by = horiz ? hi : 0;
        int mnx = s->x0 < s->x1 ? s->x0 : s->x1, mxx = s->x0 < s->x1 ? s->x1 : s->x0;
        int mny = s->y0 < s->y1 ? s->y0 : s->y1, mxy = s->y0 < s->y1 ? s->y1 : s->y0;
        return mnx + ax >= x && mxx + bx <= x1 && mny + ay >= y && mxy + by <= y1;
    }
    case SH_RECT:
        return s->x0 <= s->x1 && s->y0 <= s->y1 && s->x0 >= x && s->x1 <= x1 &&
               s->y0 >= y && s->y1 <= y1;
    }
    return 0;
}

static void test_bounds(void)
{
    icon_shape out[ICON_MAX_SHAPES];
    for (int i = 0; i < N_ICONS; i++)
        for (int night = 0; night < 2; night++)
            for (int size = ICON_MIN_SIZE; size <= 320; size++) {
                int x = 7 + size % 5, y = 100 + size % 3;
                int n = icon_shapes(icons[i], night, x, y, size, out, ICON_MAX_SHAPES);
                int bad = n < 1 || n > ICON_MAX_SHAPES;
                for (int k = 0; k < n && !bad; k++)
                    if (!shape_ok(&out[k], x, y, size)) {
                        bad = 1;
                        fprintf(stderr, "%s night=%d size=%d shape %d out of box\n",
                                icons[i], night, size, k);
                    }
                CHECK(!bad);
                /* not a full max: the icon was not cut */
                CHECK(n < ICON_MAX_SHAPES);
            }
}

/* At a typical size the icon spans most of its box and has black in it. */
static void test_extent(void)
{
    icon_shape out[ICON_MAX_SHAPES];
    for (int i = 0; i < N_ICONS; i++)
        for (int night = 0; night < 2; night++) {
            int n = icon_shapes(icons[i], night, 0, 0, 200, out, ICON_MAX_SHAPES);
            int mnx = 200, mxx = 0, mny = 200, mxy = 0, black = 0;
            for (int k = 0; k < n; k++) {
                const icon_shape *s = &out[k];
                int r = s->k == SH_DISC ? s->r : 0;
                int ax = s->k == SH_LINE && s->x1 < s->x0 ? s->x1 : s->x0;
                int bx = s->k == SH_DISC ? s->x0 : (s->x1 > s->x0 ? s->x1 : s->x0);
                int ay = s->k == SH_LINE && s->y1 < s->y0 ? s->y1 : s->y0;
                int by = s->k == SH_DISC ? s->y0 : (s->y1 > s->y0 ? s->y1 : s->y0);
                if (ax - r < mnx) mnx = ax - r;
                if (bx + r > mxx) mxx = bx + r;
                if (ay - r < mny) mny = ay - r;
                if (by + r > mxy) mxy = by + r;
                black |= s->color == 0;
            }
            CHECK(mxx - mnx >= 140);
            CHECK(mxy - mny >= 140);
            CHECK(black);
        }
}

static void test_invalid(void)
{
    icon_shape out[ICON_MAX_SHAPES];
    CHECK_INT(icon_shapes("gauge", 0, 0, 0, 200, out, ICON_MAX_SHAPES), 0);
    CHECK_INT(icon_shapes("Clear", 0, 0, 0, 200, out, ICON_MAX_SHAPES), 0);
    CHECK_INT(icon_shapes(NULL, 0, 0, 0, 200, out, ICON_MAX_SHAPES), 0);
    CHECK_INT(icon_shapes("", 0, 0, 0, 200, out, ICON_MAX_SHAPES), 0);
    CHECK_INT(icon_shapes("rain", 0, 0, 0, ICON_MIN_SIZE - 1, out, ICON_MAX_SHAPES), 0);
    CHECK_INT(icon_shapes("rain", 0, 0, 0, -5, out, ICON_MAX_SHAPES), 0);
    CHECK_INT(icon_shapes("rain", 0, 0, 0, 200, out, 0), 0);
    CHECK_INT(icon_shapes("rain", 0, 0, 0, 200, NULL, 8), 0);
}

static void test_max(void)
{
    icon_shape out[ICON_MAX_SHAPES + 1], full[ICON_MAX_SHAPES];
    int n = icon_shapes("snow", 0, 0, 0, 200, full, ICON_MAX_SHAPES);
    CHECK(n > 3);
    memset(out, 0x5A, sizeof out);
    CHECK_INT(icon_shapes("snow", 0, 0, 0, 200, out, 3), 3);
    CHECK(memcmp(out, full, 3 * sizeof *out) == 0);
    unsigned char guard[sizeof *out];
    memset(guard, 0x5A, sizeof guard);
    CHECK(memcmp(&out[3], guard, sizeof guard) == 0);   /* untouched */
}

static void test_night(void)
{
    icon_shape a[ICON_MAX_SHAPES], b[ICON_MAX_SHAPES];
    memset(a, 0, sizeof a);
    memset(b, 0, sizeof b);
    int na = icon_shapes("clear", 0, 0, 0, 200, a, ICON_MAX_SHAPES);
    int nb = icon_shapes("clear", 1, 0, 0, 200, b, ICON_MAX_SHAPES);
    CHECK(na != nb || memcmp(a, b, sizeof a) != 0);
    /* the moon has a white cut-out, the sun has none */
    int white_a = 0, white_b = 0;
    for (int k = 0; k < na; k++) white_a |= a[k].color == 0xFFFFFF;
    for (int k = 0; k < nb; k++) white_b |= b[k].color == 0xFFFFFF;
    CHECK(!white_a && white_b);

    na = icon_shapes("partly", 0, 0, 0, 200, a, ICON_MAX_SHAPES);
    nb = icon_shapes("partly", 1, 0, 0, 200, b, ICON_MAX_SHAPES);
    CHECK(na != nb || memcmp(a, b, sizeof a) != 0);

    /* night does not change the others */
    memset(a, 0, sizeof a);
    memset(b, 0, sizeof b);
    na = icon_shapes("rain", 0, 0, 0, 200, a, ICON_MAX_SHAPES);
    nb = icon_shapes("rain", 1, 0, 0, 200, b, ICON_MAX_SHAPES);
    CHECK(na == nb && memcmp(a, b, sizeof a) == 0);
}

/* Shapes move with the box. */
static void test_offset(void)
{
    icon_shape a[ICON_MAX_SHAPES], b[ICON_MAX_SHAPES];
    int na = icon_shapes("thunder", 0, 0, 0, 180, a, ICON_MAX_SHAPES);
    int nb = icon_shapes("thunder", 0, 30, 400, 180, b, ICON_MAX_SHAPES);
    CHECK_INT(na, nb);
    int same = 1;
    for (int k = 0; k < na; k++) {
        same &= b[k].x0 == a[k].x0 + 30 && b[k].y0 == a[k].y0 + 400 && b[k].r == a[k].r;
        if (a[k].k != SH_DISC)
            same &= b[k].x1 == a[k].x1 + 30 && b[k].y1 == a[k].y1 + 400;
    }
    CHECK(same);
}

int main(void)
{
    test_bounds();
    test_extent();
    test_invalid();
    test_max();
    test_night();
    test_offset();
    return TEST_DONE("test_icon");
}
