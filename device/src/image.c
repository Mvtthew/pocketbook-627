/* image.c: map image helpers. See image.h. */
#include "image.h"

#include "state.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void img_free(pbm_image *img)
{
    if (!img)
        return;
    free(img->px);
    free(img);
}

int img_dims_ok(int w, int h)
{
    if (w < 1 || h < 1 || w > PBM_IMG_MAX_SIDE || h > PBM_IMG_MAX_SIDE)
        return 0;
    return (long)w * (long)h <= PBM_IMG_MAX_BYTES;
}

static int is_ws(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

int img_header_dim(const char *line, size_t n, const char *name, int *out)
{
    if (!line || !name || !out)
        return 0;
    size_t k = strlen(name);
    if (n <= k || line[k] != ':')
        return 0;
    for (size_t i = 0; i < k; i++)
        if (tolower((unsigned char)line[i]) != tolower((unsigned char)name[i]))
            return 0;
    size_t i = k + 1;
    while (i < n && is_ws(line[i]))
        i++;
    long v = 0;
    size_t digits = 0;
    while (i < n && line[i] >= '0' && line[i] <= '9') {
        if (v < 100000000L)   /* stop growing; still rejected as too big later */
            v = v * 10 + (line[i] - '0');
        digits++;
        i++;
    }
    while (i < n && is_ws(line[i]))
        i++;
    if (digits == 0 || i != n || v <= 0 || v >= 100000000L)
        *out = IMG_HDR_BAD;  /* sent, so it must match: rejected by img_check */
    else
        *out = (int)v;
    return 1;
}

int img_check(size_t got, int w, int h, int hdr_w, int hdr_h, char *err, size_t n)
{
    if (err && n)
        err[0] = '\0';
    if (hdr_w < 0 || hdr_h < 0) {
        if (err && n)
            snprintf(err, n, "bad X-Image-%s header", hdr_w < 0 ? "Width" : "Height");
        return -1;
    }
    if ((hdr_w && hdr_w != w) || (hdr_h && hdr_h != h)) {
        if (err && n)
            snprintf(err, n, "image is %dx%d, widget wants %dx%d",
                     hdr_w ? hdr_w : w, hdr_h ? hdr_h : h, w, h);
        return -1;
    }
    size_t want = (w > 0 && h > 0) ? (size_t)w * (size_t)h : 0;
    if (got != want) {
        if (err && n)
            snprintf(err, n, "image is %zu bytes, expected %zu", got, want);
        return -1;
    }
    return 0;
}
