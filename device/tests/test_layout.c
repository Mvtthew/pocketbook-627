/* test_layout.c: layout_flow geometry (host only). */
#include <stdio.h>
#include "../src/layout.h"

static int failures;
#define CHECK(cond) do { if (!(cond)) { failures++; \
    fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); } } while (0)

#define SW 758
#define SH 1024
#define HDR 48   /* UI_HEADER_H */
#define FTR 36

static int overlap(rect a, rect b)
{
    return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
}

/* Every rect positive-sized, inside the area between header and footer,
 * no two overlapping. */
static void check_sane(const rect *r, int k, int sw, int sh, int hdr, int ftr)
{
    for (int i = 0; i < k; i++) {
        CHECK(r[i].w > 0 && r[i].h > 0);
        CHECK(r[i].x >= 0 && r[i].x + r[i].w <= sw);
        CHECK(r[i].y >= hdr && r[i].y + r[i].h <= sh - ftr);
        for (int j = i + 1; j < k; j++)
            CHECK(!overlap(r[i], r[j]));
    }
}

static int count_cols(const rect *r, int k)
{
    int c = 0;
    for (int i = 0; i < k; i++)
        if (r[i].y == r[0].y) c++;
    return c;
}

static int flow(int cols, int rows, const layout_span *sp, int n, rect *r)
{
    return layout_flow(SW, SH, HDR, FTR, cols, rows, sp, n, r, 64);
}

/* Grid column / row of a rect, given cell size and the default 758x1024. */
static int col_of(rect a, int cw) { return (a.x - 12) / (cw + 12); }
static int row_of(rect a, int ch) { return (a.y - HDR - 12) / (ch + 12); }

static unsigned lcg_state = 12345u;
static int lcg(int m)
{
    lcg_state = lcg_state * 1103515245u + 12345u;
    return (int)((lcg_state >> 16) % (unsigned)m);
}

int main(void)
{
    rect r[64];
    int k;

    /* --- old behaviour: auto cols/rows, NULL spans --- */
    k = flow(0, 0, NULL, 0, r);
    CHECK(k == 0);

    k = flow(0, 0, NULL, 1, r);
    CHECK(k == 1);
    CHECK(r[0].x == 12 && r[0].y == HDR + 12);
    CHECK(r[0].w == 361 && r[0].h == 297);
    check_sane(r, k, SW, SH, HDR, FTR);

    k = flow(0, 0, NULL, 6, r);
    CHECK(k == 6);
    CHECK(count_cols(r, k) == 2);
    for (int i = 0; i < k; i++)
        CHECK(r[i].w == 361 && r[i].h == 297);
    CHECK(r[1].x == 12 + 361 + 12);
    CHECK(r[2].y == HDR + 12 + 297 + 12);
    CHECK(r[5].y + r[5].h == 975);
    check_sane(r, k, SW, SH, HDR, FTR);

    k = flow(0, 0, NULL, 12, r);
    CHECK(k == 12);
    CHECK(count_cols(r, k) == 2);
    CHECK(r[0].h == 142);
    check_sane(r, k, SW, SH, HDR, FTR);

    k = flow(0, 0, NULL, 13, r);
    CHECK(k == 13);
    CHECK(count_cols(r, k) == 3);
    check_sane(r, k, SW, SH, HDR, FTR);

    k = flow(0, 0, NULL, 18, r);
    CHECK(k == 18);
    CHECK(count_cols(r, k) == 3);
    check_sane(r, k, SW, SH, HDR, FTR);

    k = flow(0, 0, NULL, 40, r);
    CHECK(k == 18);
    CHECK(count_cols(r, k) == 3);
    check_sane(r, k, SW, SH, HDR, FTR);

    /* row heights for explicit rows 3..6 (1024 fit) */
    {
        int want[] = { 297, 220, 173, 142 };
        for (int rows = 3; rows <= 6; rows++) {
            k = flow(2, rows, NULL, 1, r);
            CHECK(k == 1 && r[0].h == want[rows - 3]);
        }
    }

    /* --- spans, cols = 2 --- */
    {
        layout_span sp[] = { {2, 1}, {1, 1}, {1, 1} };
        k = flow(2, 0, sp, 3, r);
        CHECK(k == 3);
        CHECK(r[0].w == 734);
        CHECK(r[1].y == r[2].y && row_of(r[1], 297) == 1);
        CHECK(col_of(r[1], 361) == 0 && col_of(r[2], 361) == 1);
        check_sane(r, k, SW, SH, HDR, FTR);
    }
    {
        layout_span sp[] = { {1, 1}, {2, 1}, {1, 1} };
        k = flow(2, 0, sp, 3, r);
        CHECK(k == 3);
        CHECK(row_of(r[1], 297) == 1 && col_of(r[1], 361) == 0);
        CHECK(row_of(r[2], 297) == 2 && col_of(r[2], 361) == 0);
        check_sane(r, k, SW, SH, HDR, FTR);
    }
    {
        layout_span sp[] = { {1, 2}, {1, 1}, {1, 1}, {1, 1} };
        k = flow(2, 0, sp, 4, r);
        CHECK(k == 4);
        CHECK(r[0].h == 606);
        CHECK(row_of(r[1], 297) == 0 && col_of(r[1], 361) == 1);
        CHECK(row_of(r[2], 297) == 1 && col_of(r[2], 361) == 1);
        CHECK(row_of(r[3], 297) == 2 && col_of(r[3], 361) == 0);
        check_sane(r, k, SW, SH, HDR, FTR);
    }

    /* --- clamping --- */
    {
        layout_span sp[] = { {5, 1} };
        k = flow(2, 0, sp, 1, r);
        CHECK(k == 1 && r[0].x == 12 && r[0].w == 734);
    }
    {
        layout_span sp[] = { {1, 9} };
        k = flow(2, 0, sp, 1, r);
        CHECK(k == 1 && r[0].h == 912);
        CHECK(r[0].y == HDR + 12 && r[0].y + r[0].h == 972);
    }
    {
        layout_span sp[] = { {0, 0}, {-3, -1} };
        k = flow(2, 0, sp, 2, r);
        CHECK(k == 2 && r[0].w == 361 && r[0].h == 297 && r[1].w == 361);
    }
    k = flow(9, 0, NULL, 4, r);
    CHECK(k == 4 && count_cols(r, k) == 4 && r[0].w == 174);
    check_sane(r, k, SW, SH, HDR, FTR);

    /* --- explicit rows --- */
    k = flow(2, 2, NULL, 5, r);
    CHECK(k == 4);
    CHECK(r[0].h == 452);
    check_sane(r, k, SW, SH, HDR, FTR);

    /* --- overflow is a prefix --- */
    {
        layout_span sp[] = { {1,1}, {1,1}, {1,1}, {1,1}, {1,1}, {2,2}, {1,1} };
        k = flow(2, 3, sp, 6, r);
        CHECK(k == 5);
        k = flow(2, 3, sp, 7, r);
        CHECK(k == 5);
    }

    /* --- max smaller than n: never writes past max --- */
    rect guard = { -7, -7, -7, -7 };
    rect two[3]; two[2] = guard;
    k = layout_flow(SW, SH, HDR, FTR, 0, 0, NULL, 6, two, 2);
    CHECK(k == 2);
    CHECK(two[2].x == -7 && two[2].h == -7);

    /* --- sweep: screens x cols x rows x random span lists --- */
    {
        int sizes[][2] = { {758, 1024}, {1024, 758}, {600, 800}, {1072, 1448}, {300, 400} };
        layout_span sp[30];
        for (unsigned s = 0; s < sizeof sizes / sizeof sizes[0]; s++)
            for (int cols = 0; cols <= 5; cols++)
                for (int rows = 0; rows <= 7; rows++)
                    for (int l = 0; l < 50; l++) {
                        int n = lcg(31);
                        for (int i = 0; i < n; i++) {
                            sp[i].w = lcg(6);
                            sp[i].h = lcg(6);
                        }
                        k = layout_flow(sizes[s][0], sizes[s][1], HDR, FTR, cols, rows,
                                        sp, n, r, 64);
                        CHECK(k >= 0 && k <= (n < 24 ? n : 24));
                        check_sane(r, k, sizes[s][0], sizes[s][1], HDR, FTR);
                    }
    }

    /* --- one 1x1 widget, no footer: the full content area (map image size) --- */
    k = layout_flow(SW, SH, HDR, 0, 1, 1, NULL, 1, r, 64);
    CHECK(k == 1 && r[0].x == 12 && r[0].y == 60 && r[0].w == 734 && r[0].h == 952);

    /* --- degenerate --- */
    k = layout_flow(100, 100, HDR, FTR, 0, 0, NULL, 6, r, 64);
    CHECK(k == 0);
    k = layout_flow(SW, SH, HDR, FTR, 0, 0, NULL, 6, NULL, 64);
    CHECK(k == 0);

    if (failures) {
        fprintf(stderr, "test_layout: %d failure(s)\n", failures);
        return 1;
    }
    printf("test_layout: all passed\n");
    return 0;
}
