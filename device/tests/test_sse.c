/* test_sse.c: incremental SSE parser. */
#include "../src/sse.h"
#include "testutil.h"

#include <stdlib.h>

#define MAX_EV 16

typedef struct {
    int n;
    char event[MAX_EV][64];
    char *data[MAX_EV];
    size_t len[MAX_EV];
    char id[MAX_EV][64];
} rec_t;

static void on_event(void *ud, const char *event, const char *data, size_t len, const char *id)
{
    rec_t *r = ud;
    if (r->n >= MAX_EV) {
        r->n++;
        return;
    }
    snprintf(r->event[r->n], sizeof r->event[0], "%s", event);
    r->data[r->n] = malloc(len + 1);
    memcpy(r->data[r->n], data, len + 1); /* data is NUL-terminated */
    r->len[r->n] = len;
    snprintf(r->id[r->n], sizeof r->id[0], "%s", id);
    r->n++;
}

static void rec_clear(rec_t *r)
{
    for (int i = 0; i < MAX_EV && i < r->n; i++)
        free(r->data[i]);
    memset(r, 0, sizeof *r);
}

/* Exactly what server/src/server.ts writes on connect, then a ping, then a
 * change: `retry: 5000\n\n` + sseFrame() + `: ping\n\n` + sseFrame(). */
static const char *k_state1 =
    "{\"version\":1796361173,\"updatedAt\":\"2026-12-04T05:12:51.437Z\",\"title\":\"Demo dashboard\","
    "\"tiles\":[{\"id\":\"cpu\",\"title\":\"CPU\",\"value\":\"37\",\"unit\":\"%\",\"status\":\"ok\","
    "\"updatedAt\":\"2026-12-04T05:12:51.437Z\"}]}";
static const char *k_state2 =
    "{\"version\":1796361174,\"updatedAt\":\"2026-12-04T05:12:53.001Z\",\"title\":\"Caf\\u00e9\","
    "\"tiles\":[]}";

static char *server_stream(void)
{
    size_t cap = 4096;
    char *s = malloc(cap);
    snprintf(s, cap,
             "retry: 5000\n\n"
             "id: 1796361173\nevent: state\ndata: %s\n\n"
             ": ping\n\n"
             "id: 1796361174\nevent: state\ndata: %s\n\n"
             ": ping\n\n",
             k_state1, k_state2);
    return s;
}

static void check_server_events(const rec_t *r, const sse_parser *p)
{
    CHECK_INT(r->n, 2);
    if (r->n < 2)
        return;
    CHECK_STR(r->event[0], "state");
    CHECK_STR(r->data[0], k_state1);
    CHECK_INT(r->len[0], strlen(k_state1));
    CHECK_STR(r->id[0], "1796361173");
    CHECK_STR(r->event[1], "state");
    CHECK_STR(r->data[1], k_state2);
    CHECK_STR(r->id[1], "1796361174");
    CHECK_INT(sse_retry_ms(p), 5000);
    CHECK_STR(sse_last_id(p), "1796361174");
}

/* Translate "\n" line ends to `eol`. */
static char *with_eol(const char *s, const char *eol)
{
    size_t n = 0, el = strlen(eol);
    for (const char *c = s; *c; c++)
        n += *c == '\n' ? el : 1;
    char *out = malloc(n + 1), *o = out;
    for (const char *c = s; *c; c++) {
        if (*c == '\n') {
            memcpy(o, eol, el);
            o += el;
        } else {
            *o++ = *c;
        }
    }
    *o = '\0';
    return out;
}

static void test_server_frames(void)
{
    char *stream = server_stream();
    static const char *const eols[] = { "\n", "\r\n", "\r" };
    for (int e = 0; e < 3; e++) {
        char *s = with_eol(stream, eols[e]);
        size_t n = strlen(s);

        /* whole buffer at once */
        rec_t r = { 0 };
        sse_parser *p = sse_new(on_event, &r, 0);
        CHECK(p != NULL);
        CHECK_INT(sse_retry_ms(p), -1);
        CHECK_STR(sse_last_id(p), "");
        CHECK_INT(sse_feed(p, s, n), 0);
        check_server_events(&r, p);
        rec_clear(&r);
        sse_free(p);

        /* byte by byte (splits every CR/LF pair) */
        p = sse_new(on_event, &r, 0);
        for (size_t i = 0; i < n; i++)
            CHECK_INT(sse_feed(p, s + i, 1), 0);
        check_server_events(&r, p);
        rec_clear(&r);
        sse_free(p);

        /* every split point in two pieces */
        for (size_t cut = 0; cut <= n; cut++) {
            p = sse_new(on_event, &r, 0);
            int rc = sse_feed(p, s, cut) | sse_feed(p, s + cut, n - cut);
            if (rc != 0 || r.n != 2 || strcmp(r.data[1], k_state2) != 0 ||
                strcmp(r.data[0], k_state1) != 0 || sse_retry_ms(p) != 5000) {
                CHECK(!"split feed failed");
                fprintf(stderr, "  eol %d cut %zu\n", e, cut);
            }
            rec_clear(&r);
            sse_free(p);
        }
        free(s);
    }
    free(stream);
}

static void test_ping_only(void)
{
    rec_t r = { 0 };
    sse_parser *p = sse_new(on_event, &r, 0);
    CHECK_INT(sse_feed(p, ": ping\n\n: ping\n\n:\n\n", 18), 0);
    CHECK_INT(r.n, 0);
    /* retry block alone dispatches nothing */
    CHECK_INT(sse_feed(p, "retry: 5000\n\n", 13), 0);
    CHECK_INT(r.n, 0);
    CHECK_INT(sse_retry_ms(p), 5000);
    rec_clear(&r);
    sse_free(p);
}

static void test_fields(void)
{
    rec_t r = { 0 };
    sse_parser *p = sse_new(on_event, &r, 0);
    const char *in =
        "data: line1\ndata: line2\ndata:line3\ndata:  two spaces\n\n" /* multi-line */
        "data\n\n"                                    /* field with no colon: empty data */
        "event: custom\nunknown: x\nfoo\ndata: d\n\n" /* unknown fields ignored */
        "event: lost\n\n"                             /* no data: no dispatch, event reset */
        "data: after\n\n"                             /* default event again */
        "retry: 12x\n\nretry:\n\nretry: 250\n\n"      /* only digits */
        "id: abc\n\n"                                 /* id set without dispatch */
        "data: with id\n\n"
        "id\ndata: id cleared\n\n";
    CHECK_INT(sse_feed(p, in, strlen(in)), 0);
    CHECK_INT(r.n, 6);
    if (r.n == 6) {
        CHECK_STR(r.event[0], "message");
        CHECK_STR(r.data[0], "line1\nline2\nline3\n two spaces");
        CHECK_STR(r.event[1], "message");
        CHECK_STR(r.data[1], "");
        CHECK_INT(r.len[1], 0);
        CHECK_STR(r.event[2], "custom");
        CHECK_STR(r.data[2], "d");
        CHECK_STR(r.event[3], "message");
        CHECK_STR(r.data[3], "after");
        CHECK_STR(r.id[3], "");
        CHECK_STR(r.data[4], "with id");
        CHECK_STR(r.id[4], "abc");
        CHECK_STR(r.data[5], "id cleared");
        CHECK_STR(r.id[5], "");
    }
    CHECK_INT(sse_retry_ms(p), 250);

    /* id with NUL is ignored; data may contain NUL */
    rec_clear(&r);
    CHECK_INT(sse_feed(p, "id: 7\n\n", 7), 0);
    static const char nul_in[] = "id: a\0b\ndata: x\0y\n\n";
    CHECK_INT(sse_feed(p, nul_in, sizeof nul_in - 1), 0);
    CHECK_INT(r.n, 1);
    if (r.n == 1) {
        CHECK_STR(r.id[0], "7");
        CHECK_INT(r.len[0], 3);
        CHECK(memcmp(r.data[0], "x\0y", 4) == 0);
    }

    /* incomplete event at end of stream is not dispatched */
    rec_clear(&r);
    CHECK_INT(sse_feed(p, "data: partial\n", 14), 0);
    CHECK_INT(r.n, 0);

    /* sse_reset drops it but keeps id and retry */
    sse_reset(p);
    CHECK_INT(sse_feed(p, "\n", 1), 0);
    CHECK_INT(r.n, 0);
    CHECK_STR(sse_last_id(p), "7");
    CHECK_INT(sse_retry_ms(p), 250);

    /* reset in the middle of a line, and after a CR */
    CHECK_INT(sse_feed(p, "data: half", 10), 0);
    sse_reset(p);
    CHECK_INT(sse_feed(p, "data: new\r", 10), 0);
    sse_reset(p);
    CHECK_INT(sse_feed(p, "\ndata: z\n\n", 10), 0); /* leading LF = blank line */
    CHECK_INT(r.n, 1);
    if (r.n == 1)
        CHECK_STR(r.data[0], "z");

    /* BOM at stream start is skipped */
    rec_clear(&r);
    sse_reset(p);
    CHECK_INT(sse_feed(p, "\xEF\xBB\xBF" "data: bom\n\n", 14), 0);
    CHECK_INT(r.n, 1);
    if (r.n == 1)
        CHECK_STR(r.data[0], "bom");

    /* mixed line ends: CR LF as one terminator, LF CR as two */
    rec_clear(&r);
    CHECK_INT(sse_feed(p, "data: a\r\ndata: b\n\r", 18), 0);
    CHECK_INT(r.n, 1);
    if (r.n == 1)
        CHECK_STR(r.data[0], "a\nb");

    rec_clear(&r);
    sse_free(p);
    sse_free(NULL);
}

static void test_overflow(void)
{
    rec_t r = { 0 };
    sse_parser *p = sse_new(on_event, &r, 64);

    /* exactly at the limit is fine: "data: " + 57 bytes = 63; data 57 + LF = 58 */
    char line[256];
    memset(line, 'a', sizeof line);
    memcpy(line, "data: ", 6);
    line[63] = '\n';
    line[64] = '\n';
    CHECK_INT(sse_feed(p, line, 65), 0);
    CHECK_INT(r.n, 1);
    if (r.n == 1)
        CHECK_INT(r.len[0], 57);

    /* one long line, fed in pieces, overflows */
    rec_clear(&r);
    int rc = 0;
    for (int i = 0; i < 10 && rc == 0; i++)
        rc = sse_feed(p, "data: 0123456789", 16);
    CHECK_INT(rc, -1);
    /* the parser is usable again after the overflow */
    CHECK_INT(sse_feed(p, "\ndata: ok\n\n", 11), 0);
    CHECK_INT(r.n, 1);
    if (r.n == 1)
        CHECK_STR(r.data[0], "ok");

    /* many short data lines overflow the data buffer */
    rec_clear(&r);
    rc = 0;
    for (int i = 0; i < 20 && rc == 0; i++)
        rc = sse_feed(p, "data: 0123456789\n", 17);
    CHECK_INT(rc, -1);
    CHECK_INT(r.n, 0);

    /* 1 MB default: a 1.5 MB event fails, a 900 KB one works */
    sse_free(p);
    rec_clear(&r);
    p = sse_new(on_event, &r, 0);
    size_t big = 1536 * 1024;
    char *buf = malloc(big + 16);
    memcpy(buf, "data: ", 6);
    memset(buf + 6, 'x', big);
    CHECK_INT(sse_feed(p, buf, big + 6), -1);
    memcpy(buf + 6 + 900 * 1024, "\n\n", 2);
    CHECK_INT(sse_feed(p, buf, 6 + 900 * 1024 + 2), 0);
    CHECK_INT(r.n, 1);
    if (r.n == 1)
        CHECK_INT(r.len[0], 900 * 1024);
    free(buf);
    rec_clear(&r);
    sse_free(p);
}

int main(void)
{
    test_server_frames();
    test_ping_only();
    test_fields();
    test_overflow();
    return TEST_DONE("test_sse");
}
