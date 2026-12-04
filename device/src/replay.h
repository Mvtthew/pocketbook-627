/* replay.h: map replay strip (protocol.md `GET /api/radar/replay.gray`,
 * gray4) and the playback scheduler. Pure C: no curl, no InkView. */
#ifndef PBM_REPLAY_H
#define PBM_REPLAY_H

#include <stddef.h>

#define PBM_REPLAY_MIN_FRAMES 2
#define PBM_REPLAY_MAX_FRAMES 24
#define RP_LOAD_TIMEOUT_SEC   45.0   /* LOADING longer than this: timeout */
#define RP_ERR_SHOW_SEC       3.0    /* "Replay failed: ..." shown this long */

/* A downloaded strip: n frames of w x h, oldest first, each frame_bytes of
 * packed gray4 (two pixels per byte, high nibble first). */
typedef struct {
    char src[256];                   /* the widget replay_src it was downloaded for */
    int w, h, n;
    size_t frame_bytes;              /* replay_frame_bytes(w, h) */
    unsigned char *data;             /* malloc(n * frame_bytes) */
} pbm_replay;

/* Free data and the struct itself (from malloc). NULL is fine. */
void replay_free(pbm_replay *r);

/* Bytes of one packed frame: ceil(w*h/2); 0 when w or h < 1. */
size_t replay_frame_bytes(int w, int h);

/* Largest valid body for a w x h widget: PBM_REPLAY_MAX_FRAMES frames
 * (0 when !img_dims_ok(w, h)). A download growing past it can be aborted. */
size_t replay_max_bytes(int w, int h);

/* Check a decoded body of `got` bytes for a widget of w x h, with the
 * X-Image-Width/Height values hdr_w/hdr_h and X-Frame-Count hdr_n (each 0 =
 * header not sent, IMG_HDR_BAD = sent but invalid; parse them with
 * img_header_dim). Returns 0 if ok, else -1 with a short message in err:
 *   "bad widget size WxH"              (!img_dims_ok(w, h))
 *   "no X-Frame-Count header"
 *   "bad X-Frame-Count header"
 *   "N frames, expected 2-24"
 *   "bad X-Image-Width header"         (or Height)
 *   "frames are WxH, widget wants wxh"
 *   "N bytes, expected M"              (M = hdr_n * replay_frame_bytes) */
int replay_check(size_t got, int w, int h, int hdr_w, int hdr_h, int hdr_n,
                 char *err, size_t n);

/* Unpack frame i (0 = oldest) into 8-bit gray rows of r->w bytes at
 * dst + y*dst_stride (dst_stride >= r->w); each pixel is nibble*17. Does
 * nothing when r, r->data or dst is NULL, i is out of range or
 * dst_stride < r->w. */
void replay_unpack(const pbm_replay *r, int i, unsigned char *dst, int dst_stride);

/* Bounding box of the pixels that differ between the w x h images a and b
 * (both with row stride `stride`). Returns 0 when they are identical (outputs
 * untouched), else 1 with the box in x, y, bw, bh. */
int replay_diff_bbox(const unsigned char *a, const unsigned char *b, int w, int h,
                     int stride, int *x, int *y, int *bw, int *bh);

/* Playback scheduler. Times are seconds on any monotonic clock. */
typedef enum { RP_IDLE, RP_LOADING, RP_PLAYING, RP_HOLD, RP_ERROR } rp_phase;
typedef enum {
    RPA_NONE,     /* nothing to do now */
    RPA_DRAW,     /* draw *frame and push it with a gray partial update */
    RPA_FINISH,   /* playback (or the error message) is over: full refresh to the still image */
    RPA_TIMEOUT   /* the download took too long: abort it, show "Replay failed: timeout" */
} rp_action;
typedef struct {
    rp_phase phase;
    int frame, n;                    /* next frame to draw, frames in the strip */
    double frame_sec, hold_sec;      /* from rp_loaded */
    double t0, next_at;              /* phase start, next due time */
} rp_sched;

/* Start loading: LOADING, times out RP_LOAD_TIMEOUT_SEC after now. */
void rp_load(rp_sched *s, double now);
/* The strip is there (n frames): PLAYING, frame 0 due now. frame_sec is how
 * long each frame is shown (replay_frame_ms / 1000.0), hold_sec how much
 * longer the last frame stays (replay_hold_ms / 1000.0); negative = 0.
 * n < 1 gives IDLE. Works from any phase (a cached strip skips LOADING). */
void rp_loaded(rp_sched *s, int n, double frame_sec, double hold_sec, double now);
/* The download failed: ERROR, RPA_FINISH after RP_ERR_SHOW_SEC. */
void rp_error(rp_sched *s, double now);
/* Advance to `now`. Returns what to do and, in *frame, the frame to draw
 * (RPA_DRAW only). *next_in is the time until the next call is useful, or
 * -1 when IDLE (no timer needed); frame/next_in may be NULL.
 *   LOADING: RPA_TIMEOUT when due, then ERROR as after rp_error.
 *   PLAYING: RPA_DRAW of the next frame when due; it never skips frames: a
 *            late tick draws the next one and the one after is due
 *            frame_sec from now. After the last frame: HOLD, due
 *            frame_sec + hold_sec after it was drawn.
 *   HOLD, ERROR: RPA_FINISH when due, then IDLE. */
rp_action rp_step(rp_sched *s, double now, int *frame, double *next_in);
/* Back to IDLE from any phase (a tap or page key during the replay). */
void rp_stop(rp_sched *s);

#endif
