/* replay.c: replay strip helpers and playback scheduler. See replay.h. */
#include "replay.h"

#include "image.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void replay_free(pbm_replay *r)
{
    if (!r)
        return;
    free(r->data);
    free(r);
}

size_t replay_frame_bytes(int w, int h)
{
    if (w < 1 || h < 1)
        return 0;
    return ((size_t)w * (size_t)h + 1) / 2;
}

size_t replay_max_bytes(int w, int h)
{
    if (!img_dims_ok(w, h))
        return 0;
    return (size_t)PBM_REPLAY_MAX_FRAMES * replay_frame_bytes(w, h);
}

int replay_check(size_t got, int w, int h, int hdr_w, int hdr_h, int hdr_n,
                 char *err, size_t n)
{
    if (err && n)
        err[0] = '\0';
    if (!img_dims_ok(w, h)) {
        if (err && n)
            snprintf(err, n, "bad widget size %dx%d", w, h);
        return -1;
    }
    if (hdr_n == 0 || hdr_n < 0) {
        if (err && n)
            snprintf(err, n, "%s X-Frame-Count header", hdr_n == 0 ? "no" : "bad");
        return -1;
    }
    if (hdr_n < PBM_REPLAY_MIN_FRAMES || hdr_n > PBM_REPLAY_MAX_FRAMES) {
        if (err && n)
            snprintf(err, n, "%d frames, expected %d-%d", hdr_n,
                     PBM_REPLAY_MIN_FRAMES, PBM_REPLAY_MAX_FRAMES);
        return -1;
    }
    if (hdr_w < 0 || hdr_h < 0) {
        if (err && n)
            snprintf(err, n, "bad X-Image-%s header", hdr_w < 0 ? "Width" : "Height");
        return -1;
    }
    if ((hdr_w && hdr_w != w) || (hdr_h && hdr_h != h)) {
        if (err && n)
            snprintf(err, n, "frames are %dx%d, widget wants %dx%d",
                     hdr_w ? hdr_w : w, hdr_h ? hdr_h : h, w, h);
        return -1;
    }
    size_t want = (size_t)hdr_n * replay_frame_bytes(w, h);
    if (got != want) {
        if (err && n)
            snprintf(err, n, "%zu bytes, expected %zu", got, want);
        return -1;
    }
    return 0;
}

void replay_unpack(const pbm_replay *r, int i, unsigned char *dst, int dst_stride)
{
    if (!r || !r->data || !dst || i < 0 || i >= r->n || r->w < 1 || r->h < 1 ||
        dst_stride < r->w)
        return;
    const unsigned char *f = r->data + (size_t)i * r->frame_bytes;
    size_t p = 0;   /* pixel index in the frame */
    for (int y = 0; y < r->h; y++) {
        unsigned char *row = dst + (size_t)y * (size_t)dst_stride;
        for (int x = 0; x < r->w; x++, p++) {
            unsigned char b = f[p / 2];
            unsigned v = (p & 1) ? (b & 0x0Fu) : (b >> 4);
            row[x] = (unsigned char)(v * 17u);
        }
    }
}

int replay_diff_bbox(const unsigned char *a, const unsigned char *b, int w, int h,
                     int stride, int *x, int *y, int *bw, int *bh)
{
    if (!a || !b || w < 1 || h < 1 || stride < w)
        return 0;
    int x0 = w, y0 = h, x1 = -1, y1 = -1;
    for (int r = 0; r < h; r++) {
        const unsigned char *ra = a + (size_t)r * (size_t)stride;
        const unsigned char *rb = b + (size_t)r * (size_t)stride;
        if (memcmp(ra, rb, (size_t)w) == 0)
            continue;
        int l = 0, rr = w - 1;
        while (ra[l] == rb[l])
            l++;
        while (ra[rr] == rb[rr])
            rr--;
        if (l < x0)
            x0 = l;
        if (rr > x1)
            x1 = rr;
        if (y0 == h)
            y0 = r;
        y1 = r;
    }
    if (y1 < 0)
        return 0;
    if (x)
        *x = x0;
    if (y)
        *y = y0;
    if (bw)
        *bw = x1 - x0 + 1;
    if (bh)
        *bh = y1 - y0 + 1;
    return 1;
}

void rp_load(rp_sched *s, double now)
{
    memset(s, 0, sizeof *s);
    s->phase = RP_LOADING;
    s->t0 = now;
    s->next_at = now + RP_LOAD_TIMEOUT_SEC;
}

void rp_loaded(rp_sched *s, int n, double frame_sec, double hold_sec, double now)
{
    memset(s, 0, sizeof *s);
    if (n < 1)
        return;   /* IDLE */
    s->phase = RP_PLAYING;
    s->n = n;
    s->frame_sec = frame_sec > 0 ? frame_sec : 0;
    s->hold_sec = hold_sec > 0 ? hold_sec : 0;
    s->t0 = now;
    s->next_at = now;
}

void rp_error(rp_sched *s, double now)
{
    memset(s, 0, sizeof *s);
    s->phase = RP_ERROR;
    s->t0 = now;
    s->next_at = now + RP_ERR_SHOW_SEC;
}

void rp_stop(rp_sched *s)
{
    memset(s, 0, sizeof *s);
    s->phase = RP_IDLE;
}

rp_action rp_step(rp_sched *s, double now, int *frame, double *next_in)
{
    rp_action a = RPA_NONE;
    if (s->phase != RP_IDLE && now >= s->next_at) {
        switch (s->phase) {
        case RP_LOADING:
            rp_error(s, now);
            a = RPA_TIMEOUT;
            break;
        case RP_PLAYING:
            if (frame)
                *frame = s->frame;
            a = RPA_DRAW;
            if (++s->frame >= s->n) {
                s->phase = RP_HOLD;
                s->t0 = now;
                s->next_at = now + s->frame_sec + s->hold_sec;
            } else {
                s->next_at = now + s->frame_sec;
            }
            break;
        case RP_HOLD:
        case RP_ERROR:
            rp_stop(s);
            a = RPA_FINISH;
            break;
        case RP_IDLE:
            break;
        }
    }
    if (next_in)
        *next_in = s->phase == RP_IDLE ? -1.0
                 : (s->next_at > now ? s->next_at - now : 0.0);
    return a;
}
