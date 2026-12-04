/* test_replay.c: replay_frame_bytes, replay_max_bytes, replay_check,
 * replay_unpack, replay_diff_bbox, replay_free and the rp_* scheduler. */
#include "../src/replay.h"
#include "../src/image.h"
#include "testutil.h"

#include <stdlib.h>

static void test_sizes(void)
{
    CHECK_INT(replay_frame_bytes(0, 5), 0);
    CHECK_INT(replay_frame_bytes(5, -1), 0);
    CHECK_INT(replay_frame_bytes(1, 1), 1);
    CHECK_INT(replay_frame_bytes(2, 1), 1);
    CHECK_INT(replay_frame_bytes(3, 3), 5);
    CHECK_INT(replay_frame_bytes(734, 864), 317088);
    CHECK_INT(replay_frame_bytes(1024, 768), 393216);
    CHECK_INT(replay_max_bytes(1024, 768), 9437184);   /* protocol: 9 MiB */
    CHECK_INT(replay_max_bytes(1024, 1024), 0);
    CHECK_INT(replay_max_bytes(0, 10), 0);
    CHECK_INT(replay_max_bytes(3, 3), 24 * 5);
}

static int chk(size_t got, int w, int h, int hw, int hh, int hn, char *err)
{
    return replay_check(got, w, h, hw, hh, hn, err, 128);
}

static void test_check(void)
{
    char err[128];
    size_t fb = replay_frame_bytes(3, 3);   /* 5 */
    CHECK_INT(chk(2 * fb, 3, 3, 0, 0, 2, err), 0);
    CHECK_STR(err, "");
    CHECK_INT(chk(24 * fb, 3, 3, 3, 3, 24, err), 0);
    CHECK_INT(chk(13 * fb, 3, 3, 3, 0, 13, err), 0);

    CHECK_INT(chk(2 * fb, 3, 3, 0, 0, 0, err), -1);
    CHECK_STR(err, "no X-Frame-Count header");
    CHECK_INT(chk(2 * fb, 3, 3, 0, 0, IMG_HDR_BAD, err), -1);
    CHECK_STR(err, "bad X-Frame-Count header");
    CHECK_INT(chk(fb, 3, 3, 0, 0, 1, err), -1);
    CHECK_STR(err, "1 frames, expected 2-24");
    CHECK_INT(chk(25 * fb, 3, 3, 0, 0, 25, err), -1);
    CHECK_STR(err, "25 frames, expected 2-24");

    CHECK_INT(chk(2 * fb, 3, 3, IMG_HDR_BAD, 0, 2, err), -1);
    CHECK_STR(err, "bad X-Image-Width header");
    CHECK_INT(chk(2 * fb, 3, 3, 3, IMG_HDR_BAD, 2, err), -1);
    CHECK_STR(err, "bad X-Image-Height header");
    CHECK_INT(chk(2 * fb, 3, 3, 4, 0, 2, err), -1);
    CHECK_STR(err, "frames are 4x3, widget wants 3x3");
    CHECK_INT(chk(2 * fb, 3, 3, 0, 2, 2, err), -1);
    CHECK_STR(err, "frames are 3x2, widget wants 3x3");

    CHECK_INT(chk(2 * fb - 1, 3, 3, 3, 3, 2, err), -1);
    CHECK_STR(err, "9 bytes, expected 10");
    CHECK_INT(chk(3 * fb, 3, 3, 3, 3, 2, err), -1);
    CHECK_STR(err, "15 bytes, expected 10");
    CHECK_INT(chk(0, 3, 3, 3, 3, 2, err), -1);
    CHECK_STR(err, "0 bytes, expected 10");

    CHECK_INT(chk(10, 0, 3, 0, 0, 2, err), -1);
    CHECK_STR(err, "bad widget size 0x3");
    CHECK_INT(chk(10, 1024, 1024, 0, 0, 2, err), -1);
    CHECK_STR(err, "bad widget size 1024x1024");

    /* NULL/short err is fine */
    CHECK_INT(replay_check(1, 3, 3, 0, 0, 2, NULL, 0), -1);
    char tiny[4];
    CHECK_INT(replay_check(1, 3, 3, 0, 0, 2, tiny, sizeof tiny), -1);
    CHECK_STR(tiny, "1 b");
}

static void test_unpack(void)
{
    /* 3x3 (odd count), 2 frames of 5 bytes */
    unsigned char data[10] = {
        0x0F, 0x12, 0x34, 0x56, 0x70,     /* frame 0: 0 15 1 2 3 4 5 6 7 (pad 0) */
        0xFE, 0xDC, 0xBA, 0x98, 0x7F,     /* frame 1: 15 14 .. 7, pad nibble F ignored */
    };
    pbm_replay r = {"/r", 3, 3, 2, 5, data};
    unsigned char dst[4 * 3];
    memset(dst, 0xAA, sizeof dst);
    replay_unpack(&r, 0, dst, 4);            /* stride 4 > w */
    static const unsigned char want0[12] = {
        0, 255, 17, 0xAA,
        34, 51, 68, 0xAA,
        85, 102, 119, 0xAA,
    };
    CHECK(memcmp(dst, want0, sizeof dst) == 0);
    replay_unpack(&r, 1, dst, 4);
    static const unsigned char want1[12] = {
        255, 238, 221, 0xAA,
        204, 187, 170, 0xAA,
        153, 136, 119, 0xAA,
    };
    CHECK(memcmp(dst, want1, sizeof dst) == 0);

    /* no-ops: bad index, short stride, NULLs */
    unsigned char keep[12];
    memcpy(keep, dst, sizeof keep);
    replay_unpack(&r, 2, dst, 4);
    replay_unpack(&r, -1, dst, 4);
    replay_unpack(&r, 0, dst, 2);
    replay_unpack(NULL, 0, dst, 4);
    replay_unpack(&r, 0, NULL, 4);
    pbm_replay empty = {"", 3, 3, 2, 5, NULL};
    replay_unpack(&empty, 0, dst, 4);
    CHECK(memcmp(dst, keep, sizeof dst) == 0);

    /* even width, stride == w */
    unsigned char d2[2] = {0x8F, 0x01};
    pbm_replay r2 = {"", 2, 2, 1, 2, d2};
    unsigned char o2[4];
    replay_unpack(&r2, 0, o2, 2);
    CHECK_INT(o2[0], 136);
    CHECK_INT(o2[1], 255);
    CHECK_INT(o2[2], 0);
    CHECK_INT(o2[3], 17);
}

static void test_diff(void)
{
    enum { W = 5, H = 4, S = 7 };
    unsigned char a[S * H], b[S * H];
    memset(a, 100, sizeof a);
    memcpy(b, a, sizeof b);
    int x = -9, y = -9, bw = -9, bh = -9;
    CHECK_INT(replay_diff_bbox(a, b, W, H, S, &x, &y, &bw, &bh), 0);
    CHECK_INT(x, -9);
    /* a difference in the stride padding does not count */
    b[W] = 1;
    b[S * 3 + 6] = 1;
    CHECK_INT(replay_diff_bbox(a, b, W, H, S, &x, &y, &bw, &bh), 0);

    b[S * 2 + 3] = 0;                        /* one pixel */
    CHECK_INT(replay_diff_bbox(a, b, W, H, S, &x, &y, &bw, &bh), 1);
    CHECK_INT(x, 3);
    CHECK_INT(y, 2);
    CHECK_INT(bw, 1);
    CHECK_INT(bh, 1);

    memcpy(b, a, sizeof b);
    b[0] = 0;                                /* two corners */
    b[S * (H - 1) + W - 1] = 0;
    CHECK_INT(replay_diff_bbox(a, b, W, H, S, &x, &y, &bw, &bh), 1);
    CHECK_INT(x, 0);
    CHECK_INT(y, 0);
    CHECK_INT(bw, W);
    CHECK_INT(bh, H);

    memcpy(b, a, sizeof b);
    b[S * 0 + 4] = 0;                        /* top-right and bottom-left */
    b[S * 3 + 0] = 0;
    CHECK_INT(replay_diff_bbox(a, b, W, H, S, &x, &y, &bw, &bh), 1);
    CHECK_INT(x, 0);
    CHECK_INT(bw, W);
    CHECK_INT(bh, H);

    memset(b, 0, sizeof b);                  /* full frame */
    CHECK_INT(replay_diff_bbox(a, b, W, H, S, &x, &y, &bw, &bh), 1);
    CHECK_INT(x, 0);
    CHECK_INT(y, 0);
    CHECK_INT(bw, W);
    CHECK_INT(bh, H);

    memcpy(b, a, sizeof b);                  /* middle rows, NULL outputs ok */
    b[S * 1 + 1] = 0;
    b[S * 2 + 2] = 0;
    CHECK_INT(replay_diff_bbox(a, b, W, H, S, NULL, NULL, &bw, &bh), 1);
    CHECK_INT(bw, 2);
    CHECK_INT(bh, 2);
    CHECK_INT(replay_diff_bbox(a, b, W, H, W - 1, &x, &y, &bw, &bh), 0); /* bad stride */
    CHECK_INT(replay_diff_bbox(NULL, b, W, H, S, &x, &y, &bw, &bh), 0);
}

static void test_free(void)
{
    replay_free(NULL);
    pbm_replay *r = calloc(1, sizeof *r);
    CHECK(r != NULL);
    if (r) {
        r->data = malloc(10);
        replay_free(r);
    }
}

static int near(double a, double b)
{
    return a - b < 1e-9 && b - a < 1e-9;
}

static void test_sched(void)
{
    rp_sched s;
    int f = -1;
    double nx = 0;

    /* idle */
    rp_stop(&s);
    CHECK_INT(rp_step(&s, 5.0, &f, &nx), RPA_NONE);
    CHECK(near(nx, -1));

    /* LOADING -> timeout -> ERROR -> FINISH */
    rp_load(&s, 100.0);
    CHECK_INT(s.phase, RP_LOADING);
    CHECK_INT(rp_step(&s, 110.0, &f, &nx), RPA_NONE);
    CHECK(near(nx, 35.0));
    CHECK_INT(rp_step(&s, 145.0, &f, &nx), RPA_TIMEOUT);
    CHECK_INT(s.phase, RP_ERROR);
    CHECK(near(nx, RP_ERR_SHOW_SEC));
    CHECK_INT(rp_step(&s, 147.0, &f, &nx), RPA_NONE);
    CHECK_INT(rp_step(&s, 148.0, &f, &nx), RPA_FINISH);
    CHECK_INT(s.phase, RP_IDLE);
    CHECK(near(nx, -1));

    /* rp_error */
    rp_load(&s, 0.0);
    rp_error(&s, 2.0);
    CHECK_INT(s.phase, RP_ERROR);
    CHECK_INT(rp_step(&s, 4.9, NULL, NULL), RPA_NONE);
    CHECK_INT(rp_step(&s, 5.0, NULL, NULL), RPA_FINISH);

    /* LOADING -> loaded (3 frames, 1 s, hold 2 s) -> DRAW 0..2 -> HOLD -> FINISH */
    rp_load(&s, 0.0);
    rp_loaded(&s, 3, 1.0, 2.0, 10.0);
    CHECK_INT(s.phase, RP_PLAYING);
    CHECK_INT(rp_step(&s, 10.0, &f, &nx), RPA_DRAW);
    CHECK_INT(f, 0);
    CHECK(near(nx, 1.0));
    CHECK_INT(rp_step(&s, 10.5, &f, &nx), RPA_NONE);
    CHECK(near(nx, 0.5));
    CHECK_INT(rp_step(&s, 11.0, &f, &nx), RPA_DRAW);
    CHECK_INT(f, 1);
    CHECK_INT(rp_step(&s, 12.0, &f, &nx), RPA_DRAW);
    CHECK_INT(f, 2);
    CHECK_INT(s.phase, RP_HOLD);
    CHECK(near(nx, 3.0));                    /* last frame: 1 s + hold 2 s */
    CHECK_INT(rp_step(&s, 14.9, &f, &nx), RPA_NONE);
    CHECK_INT(rp_step(&s, 15.0, &f, &nx), RPA_FINISH);
    CHECK_INT(s.phase, RP_IDLE);
    CHECK_INT(rp_step(&s, 20.0, &f, &nx), RPA_NONE);

    /* a late tick draws the next frame (no skipping), rescheduled from now */
    rp_loaded(&s, 4, 0.25, 0.0, 0.0);
    CHECK_INT(rp_step(&s, 0.0, &f, &nx), RPA_DRAW);
    CHECK_INT(f, 0);
    CHECK_INT(rp_step(&s, 3.0, &f, &nx), RPA_DRAW);    /* very late */
    CHECK_INT(f, 1);
    CHECK(near(nx, 0.25));
    CHECK(near(s.next_at, 3.25));
    CHECK_INT(rp_step(&s, 3.2, &f, &nx), RPA_NONE);
    CHECK_INT(rp_step(&s, 3.3, &f, &nx), RPA_DRAW);
    CHECK_INT(f, 2);
    CHECK_INT(rp_step(&s, 3.55, &f, &nx), RPA_DRAW);
    CHECK_INT(f, 3);
    CHECK(near(nx, 0.25));                   /* hold 0: last frame shown 1 frame time */
    CHECK_INT(rp_step(&s, 3.8, &f, &nx), RPA_FINISH);

    /* loaded with a cached strip (no LOADING), negative times clamp to 0 */
    rp_stop(&s);
    rp_loaded(&s, 2, -1.0, -1.0, 1.0);
    CHECK_INT(rp_step(&s, 1.0, &f, &nx), RPA_DRAW);
    CHECK(near(nx, 0));
    CHECK_INT(rp_step(&s, 1.0, &f, &nx), RPA_DRAW);
    CHECK_INT(f, 1);
    CHECK_INT(rp_step(&s, 1.0, &f, &nx), RPA_FINISH);
    rp_loaded(&s, 0, 1.0, 1.0, 0.0);
    CHECK_INT(s.phase, RP_IDLE);

    /* rp_stop from every phase */
    rp_load(&s, 0.0);
    rp_stop(&s);
    CHECK_INT(s.phase, RP_IDLE);
    rp_loaded(&s, 3, 1.0, 1.0, 0.0);
    rp_step(&s, 0.0, &f, &nx);
    rp_stop(&s);
    CHECK_INT(s.phase, RP_IDLE);
    CHECK_INT(rp_step(&s, 100.0, &f, &nx), RPA_NONE);
    rp_loaded(&s, 1, 1.0, 1.0, 0.0);
    rp_step(&s, 0.0, &f, &nx);
    CHECK_INT(s.phase, RP_HOLD);
    rp_stop(&s);
    CHECK_INT(s.phase, RP_IDLE);
    rp_error(&s, 0.0);
    rp_stop(&s);
    CHECK_INT(s.phase, RP_IDLE);
    CHECK_INT(rp_step(&s, 100.0, &f, &nx), RPA_NONE);
    CHECK(near(nx, -1));
}

int main(void)
{
    test_sizes();
    test_check();
    test_unpack();
    test_diff();
    test_free();
    test_sched();
    return TEST_DONE("test_replay");
}
