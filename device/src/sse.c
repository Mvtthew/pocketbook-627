/* sse.c: incremental Server-Sent Events parser. See sse.h.
 * Follows the WHATWG "event stream interpretation" rules. */
#include "sse.h"

#include <stdlib.h>
#include <string.h>

#define SSE_EVENT_MAX 64 /* longer event types are cut (they are unknown anyway) */
#define SSE_ID_MAX 256   /* longer ids are cut */

struct sse_parser {
    sse_event_cb cb;
    void *ud;
    size_t max;

    char *line;      /* current, incomplete line */
    size_t line_len, line_cap;
    char *data;      /* data buffer of the current event */
    size_t data_len, data_cap;
    int have_data;
    char event[SSE_EVENT_MAX + 1];

    char last_id[SSE_ID_MAX + 1];
    long retry;
    int pending_cr;  /* last byte was CR: skip a following LF */
    int first_line;  /* strip a UTF-8 BOM from the first line */
};

static int reserve(char **buf, size_t *cap, size_t need)
{
    if (need <= *cap)
        return 0;
    size_t nc = *cap ? *cap : 256;
    while (nc < need)
        nc *= 2;
    char *nb = realloc(*buf, nc);
    if (!nb)
        return -1;
    *buf = nb;
    *cap = nc;
    return 0;
}

sse_parser *sse_new(sse_event_cb cb, void *ud, size_t max_event_bytes)
{
    sse_parser *p = calloc(1, sizeof *p);
    if (!p)
        return NULL;
    p->cb = cb;
    p->ud = ud;
    p->max = max_event_bytes ? max_event_bytes : SSE_DEFAULT_MAX_EVENT;
    p->retry = -1;
    p->first_line = 1;
    return p;
}

void sse_reset(sse_parser *p)
{
    p->line_len = 0;
    p->data_len = 0;
    p->have_data = 0;
    p->event[0] = '\0';
    p->pending_cr = 0;
    p->first_line = 1;
}

void sse_free(sse_parser *p)
{
    if (!p)
        return;
    free(p->line);
    free(p->data);
    free(p);
}

long sse_retry_ms(const sse_parser *p) { return p->retry; }
const char *sse_last_id(const sse_parser *p) { return p->last_id; }

static void copy_field(char *dst, size_t cap, const char *v, size_t vlen)
{
    if (vlen > cap)
        vlen = cap;
    memcpy(dst, v, vlen);
    dst[vlen] = '\0';
}

static int field_is(const char *name, size_t nlen, const char *want)
{
    return nlen == strlen(want) && memcmp(name, want, nlen) == 0;
}

static void dispatch(sse_parser *p)
{
    if (p->have_data) {
        size_t len = p->data_len;
        if (len > 0 && p->data[len - 1] == '\n')
            len--; /* every data line added a trailing LF */
        if (p->data)
            p->data[len] = '\0';
        if (p->cb)
            p->cb(p->ud, p->event[0] ? p->event : "message", p->data ? p->data : "", len,
                  p->last_id);
    }
    p->data_len = 0;
    p->have_data = 0;
    p->event[0] = '\0';
}

/* Process one complete line (without its terminator). */
static int process_line(sse_parser *p, const char *s, size_t n)
{
    if (p->first_line) {
        p->first_line = 0;
        if (n >= 3 && (unsigned char)s[0] == 0xEF && (unsigned char)s[1] == 0xBB &&
            (unsigned char)s[2] == 0xBF) {
            s += 3;
            n -= 3;
        }
    }
    if (n == 0) {
        dispatch(p);
        return 0;
    }
    if (s[0] == ':')
        return 0; /* comment */

    const char *colon = memchr(s, ':', n);
    size_t nlen = colon ? (size_t)(colon - s) : n;
    const char *v = colon ? colon + 1 : s + n;
    size_t vlen = colon ? n - nlen - 1 : 0;
    if (vlen > 0 && v[0] == ' ') {
        v++;
        vlen--;
    }

    if (field_is(s, nlen, "event")) {
        copy_field(p->event, SSE_EVENT_MAX, v, vlen);
    } else if (field_is(s, nlen, "data")) {
        if (p->data_len + vlen + 1 > p->max)
            return -1;
        if (reserve(&p->data, &p->data_cap, p->data_len + vlen + 2) < 0)
            return -1;
        memcpy(p->data + p->data_len, v, vlen);
        p->data_len += vlen;
        p->data[p->data_len++] = '\n';
        p->have_data = 1;
    } else if (field_is(s, nlen, "id")) {
        if (!memchr(v, '\0', vlen))
            copy_field(p->last_id, SSE_ID_MAX, v, vlen);
    } else if (field_is(s, nlen, "retry")) {
        int ok = vlen > 0;
        long r = 0;
        for (size_t i = 0; ok && i < vlen; i++) {
            if (v[i] < '0' || v[i] > '9')
                ok = 0;
            else if (r < 100000000L) /* cap at ~1 day; avoids overflow */
                r = r * 10 + (v[i] - '0');
        }
        if (ok)
            p->retry = r;
    }
    /* other fields are ignored */
    return 0;
}

static int fail(sse_parser *p)
{
    sse_reset(p);
    return -1;
}

int sse_feed(sse_parser *p, const char *buf, size_t n)
{
    size_t i = 0;
    while (i < n) {
        if (p->pending_cr) {
            p->pending_cr = 0;
            if (buf[i] == '\n') {
                i++;
                continue;
            }
        }
        /* find the next line terminator */
        size_t j = i;
        while (j < n && buf[j] != '\n' && buf[j] != '\r')
            j++;
        size_t chunk = j - i;
        if (chunk) {
            if (p->line_len + chunk > p->max)
                return fail(p);
            if (reserve(&p->line, &p->line_cap, p->line_len + chunk) < 0)
                return fail(p);
            memcpy(p->line + p->line_len, buf + i, chunk);
            p->line_len += chunk;
        }
        if (j == n)
            break; /* line continues in the next feed */
        p->pending_cr = buf[j] == '\r';
        size_t len = p->line_len;
        p->line_len = 0;
        if (process_line(p, p->line ? p->line : "", len) < 0)
            return fail(p);
        i = j + 1;
    }
    return 0;
}
