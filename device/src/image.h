/* image.h: map image buffer and download checks (protocol.md
 * `GET /api/map.gray`). Pure C: no curl, no InkView. */
#ifndef PBM_IMAGE_H
#define PBM_IMAGE_H

#include <stddef.h>

/* An 8-bit gray image: w*h bytes in px, rows top to bottom, no padding. */
typedef struct {
    char src[256];                   /* the widget src it was downloaded for */
    char owner[130];                 /* that widget's img_owner (state.h), "" = unknown */
    int w, h;
    unsigned char *px;               /* malloc(w*h) */
} pbm_image;

/* Free px and the struct itself (from malloc). NULL is fine. */
void img_free(pbm_image *img);

/* 1 if w, h are each 1..PBM_IMG_MAX_SIDE and w*h <= PBM_IMG_MAX_BYTES. */
int img_dims_ok(int w, int h);

/* A header value that was sent but is not a positive integer. */
#define IMG_HDR_BAD (-1)

/* Parse one HTTP header line (n bytes, not NUL-terminated, may end in
 * CR/LF) named `name` (e.g. "X-Image-Width"; case-insensitive). The value
 * may be surrounded by spaces/tabs and must be a positive integer with
 * nothing after it. Returns 1 if the line is that header, with *out set to
 * the value, or IMG_HDR_BAD when the value is not valid (0, negative, not
 * a number, too big); else 0 (*out untouched). */
int img_header_dim(const char *line, size_t n, const char *name, int *out);

/* Check a downloaded body of `got` bytes for a widget of w x h, with the
 * X-Image-Width/Height values hdr_w/hdr_h (0 = header not sent,
 * IMG_HDR_BAD = sent but invalid). Returns 0 if ok, else -1 with a
 * message in err:
 *   "bad X-Image-Width header"         (or Height: sent but invalid)
 *   "image is WxH, widget wants wxh"   (a header disagrees)
 *   "image is N bytes, expected M"     (wrong length) */
int img_check(size_t got, int w, int h, int hdr_w, int hdr_h, char *err, size_t n);

#endif
