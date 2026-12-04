/* net.c: network worker thread. Polls GET /api/state or follows
 * GET /api/events (SSE), publishes parsed states into shared_t.
 * A second thread (the image worker, started and joined by the first)
 * downloads the map image named in shared_t.img_want on its own
 * connection (protocol.md `GET /api/map.gray`).
 * No InkView here, ever: this runs on the worker threads. */
#include "net.h"

#include <curl/curl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#if defined(__linux__)
#include <arpa/nameser.h>
#include <netinet/in.h>
#include <resolv.h>
#define PBM_HAVE_RES_INIT 1
#endif

#include "image.h"
#include "log.h"
#include "sse.h"
#include "state.h"

#define NET_UA "pbmonitor/0.1"
#define NET_BODY_MAX (256 * 1024)
#define NET_CONNECT_TIMEOUT 10L
#define NET_POLL_TIMEOUT 20L
#define NET_BACKOFF_MIN 5.0
#define NET_BACKOFF_MAX 60.0
#define NET_WAIT_NET_STEP 2.0
#define NET_STREAM_OK_SEC 30.0 /* an SSE stream this old counts as good */
#define IMG_TIMEOUT 60L
#define IMG_IDLE_WAIT 60.0 /* re-check period while there is nothing to fetch */

/* Result of one attempt. */
enum { R_OK, R_FAIL, R_STOPPED, R_FORCED };

/* Why a callback aborted the transfer. */
enum { AB_NONE, AB_STOP, AB_FORCE, AB_TIMEOUT, AB_STATUS, AB_TOOBIG, AB_SSE };

typedef struct {
    shared_t *sh;
    pbm_config cfg;
    unsigned net_gen_seen;
    unsigned rnd;

    /* per request */
    char errbuf[CURL_ERROR_SIZE];
    char err[128];
    int abort_reason;
    int need_net; /* the failure looks like a network problem */

    /* poll */
    char etag[128];     /* last ETag of a parsed 200 */
    char hdr_etag[128]; /* ETag of the current response */
    char *body;
    size_t body_len, body_cap;

    /* sse */
    sse_parser *sp;
    char good_id[260]; /* id of the last state event parsed and published;
                        * sent as Last-Event-ID (not sse_last_id, which may
                        * belong to a partial, oversize or garbage event) */
    int got_state;     /* this stream delivered a good state */
    CURL *h;
    int status_checked, got_200;
    double got_200_mono;
    long http_code;
    double last_byte_mono;
} net_ctx;

/* ---- shared_t helpers ------------------------------------------------- */

/* Set conn/err; bump seq only if something changed. */
static void set_conn(net_ctx *c, conn_state st, const char *err)
{
    shared_t *sh = c->sh;
    if (!err)
        err = "";
    pthread_mutex_lock(&sh->mu);
    if (sh->conn != st || strcmp(sh->err, err) != 0) {
        LOGI("net: %s -> %s%s%s", conn_state_name(sh->conn), conn_state_name(st),
             *err ? ": " : "", err);
        sh->conn = st;
        snprintf(sh->err, sizeof sh->err, "%s", err);
        sh->seq++;
        pthread_cond_broadcast(&sh->cv);
    }
    pthread_mutex_unlock(&sh->mu);
}

static void touch_ok_locked(shared_t *sh)
{
    sh->last_ok_wall = time(NULL);
    sh->last_ok_mono = mono_now();
}

static void touch_ok(net_ctx *c)
{
    pthread_mutex_lock(&c->sh->mu);
    touch_ok_locked(c->sh);
    pthread_mutex_unlock(&c->sh->mu);
}

/* Hand a new state to the UI (takes ownership of st). */
static void publish(net_ctx *c, dash_state *st)
{
    shared_t *sh = c->sh;
    /* log before the handoff: after the unlock the UI may free st */
    LOGI("net: state v=%lld pages=%d widgets=%d", st->version, st->n_pages,
         st->n_widgets_all);
    if (st->n_pages_total > st->n_pages)
        LOGW("net: %d pages in the document, only the first %d kept", st->n_pages_total,
             st->n_pages);
    for (int i = 0; i < st->n_pages; i++)
        if (st->pages[i].n_widgets_total > st->pages[i].n_widgets)
            LOGW("net: page '%s' has %d widgets, only the first %d kept", st->pages[i].id,
                 st->pages[i].n_widgets_total, st->pages[i].n_widgets);
    /* the image worker's want: copies, st belongs to the UI after unlock */
    const widget_t *mw = state_find_image(st);
    pthread_mutex_lock(&sh->mu);
    if (mw) {
        snprintf(sh->img_want, sizeof sh->img_want, "%s", mw->src);
        sh->img_want_w = mw->img_w;
        sh->img_want_h = mw->img_h;
    } else {
        sh->img_want[0] = '\0';
        sh->img_want_w = sh->img_want_h = 0;
    }
    if (sh->pending) {
        LOGD("net: dropping untaken state v=%lld", sh->pending->version);
        state_free(sh->pending);
    }
    sh->pending = st;
    if (sh->conn != CONN_LIVE)
        LOGI("net: %s -> LIVE", conn_state_name(sh->conn));
    sh->conn = CONN_LIVE;
    sh->err[0] = '\0';
    touch_ok_locked(sh);
    sh->seq++;
    pthread_cond_broadcast(&sh->cv);
    pthread_mutex_unlock(&sh->mu);
}

static void set_need_net(net_ctx *c)
{
    pthread_mutex_lock(&c->sh->mu);
    c->sh->need_net = 1;
    pthread_cond_broadcast(&c->sh->cv);
    pthread_mutex_unlock(&c->sh->mu);
}

/* Wait up to secs; returns early on stop or force. Returns 1 if stop. */
static int wait_for(net_ctx *c, double secs)
{
    shared_t *sh = c->sh;
    double deadline = mono_now() + secs;
    pthread_mutex_lock(&sh->mu);
    while (!sh->stop && !sh->force) {
        double rem = deadline - mono_now();
        if (rem <= 0)
            break;
        shared_timedwait(sh, rem);
    }
    int s = sh->stop;
    pthread_mutex_unlock(&sh->mu);
    return s;
}

/* Wait for net_ok (or stop); reload the resolver when net_gen moved.
 * Clears force (the attempt that follows serves it). Returns 1 if stop. */
static int gate_net(net_ctx *c)
{
    shared_t *sh = c->sh;
    int reload = 0;
    pthread_mutex_lock(&sh->mu);
    if (!sh->net_ok && !sh->stop) {
        sh->need_net = 1;
        if (sh->conn != CONN_WAIT_NET) {
            LOGI("net: %s -> WAIT_NET", conn_state_name(sh->conn));
            sh->conn = CONN_WAIT_NET;
            sh->seq++;
        }
        pthread_cond_broadcast(&sh->cv);
        /* Ask again on every step: the UI clears need_net after each
         * connect attempt, and the AP may come back at any time. */
        while (!sh->net_ok && !sh->stop) {
            sh->need_net = 1;
            shared_timedwait(sh, NET_WAIT_NET_STEP);
        }
    }
    if (sh->net_gen != c->net_gen_seen) {
        c->net_gen_seen = sh->net_gen;
        reload = 1;
    }
    sh->force = 0;
    int s = sh->stop;
    pthread_mutex_unlock(&sh->mu);
    if (reload && !s) {
#ifdef PBM_HAVE_RES_INIT
        LOGI("net: network changed, res_init");
        res_init();
#else
        LOGD("net: network changed (no res_init on this platform)");
#endif
    }
    return s;
}

/* ---- backoff -------------------------------------------------------- */

static double next_backoff(double cur, double base, double cap)
{
    if (base < NET_BACKOFF_MIN)
        base = NET_BACKOFF_MIN;
    if (cap < base)
        cap = base;
    double b = cur <= 0 ? base : cur * 2;
    return b > cap ? cap : b;
}

static double jitter(unsigned *rnd, double secs)
{
    double r = (double)rand_r(rnd) / RAND_MAX; /* 0..1 */
    return secs * (0.8 + 0.4 * r);
}

/* ---- curl plumbing ------------------------------------------------------ */

static int xferinfo_cb(void *ud, curl_off_t dlt, curl_off_t dln, curl_off_t ult, curl_off_t uln)
{
    (void)dlt; (void)dln; (void)ult; (void)uln;
    net_ctx *c = ud;
    pthread_mutex_lock(&c->sh->mu);
    int stop = c->sh->stop, force = c->sh->force;
    pthread_mutex_unlock(&c->sh->mu);
    if (stop) {
        c->abort_reason = AB_STOP;
        return 1;
    }
    if (c->cfg.mode == MODE_SSE) {
        if (force) {
            c->abort_reason = AB_FORCE;
            return 1;
        }
        if (mono_now() - c->last_byte_mono > c->cfg.sse_timeout_sec) {
            c->abort_reason = AB_TIMEOUT;
            return 1;
        }
    }
    return 0;
}

static CURL *new_handle(net_ctx *c, const char *path)
{
    char url[512];
    snprintf(url, sizeof url, "%s%s", c->cfg.server_url, path);
    CURL *h = curl_easy_init();
    if (!h)
        return NULL;
    c->errbuf[0] = '\0';
    c->abort_reason = AB_NONE;
    c->need_net = 0;
    c->err[0] = '\0';
    curl_easy_setopt(h, CURLOPT_URL, url);
    curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT, NET_CONNECT_TIMEOUT);
    curl_easy_setopt(h, CURLOPT_TCP_KEEPALIVE, 1L);
    curl_easy_setopt(h, CURLOPT_USERAGENT, NET_UA);
    curl_easy_setopt(h, CURLOPT_ERRORBUFFER, c->errbuf);
    curl_easy_setopt(h, CURLOPT_FOLLOWLOCATION, 0L);
#if LIBCURL_VERSION_NUM >= 0x075500 /* 7.85.0 */
    curl_easy_setopt(h, CURLOPT_PROTOCOLS_STR, "http");
#else
    curl_easy_setopt(h, CURLOPT_PROTOCOLS, (long)CURLPROTO_HTTP);
#endif
    curl_easy_setopt(h, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(h, CURLOPT_XFERINFOFUNCTION, xferinfo_cb);
    curl_easy_setopt(h, CURLOPT_XFERINFODATA, c);
    return h;
}

/* Fill c->err from a failed perform; flag network-looking errors. */
static void curl_fail(net_ctx *c, CURLcode rc)
{
    snprintf(c->err, sizeof c->err, "%s", c->errbuf[0] ? c->errbuf : curl_easy_strerror(rc));
    size_t l = strlen(c->err);
    if (l && c->err[l - 1] == '\n')
        c->err[l - 1] = '\0';
    if (rc == CURLE_COULDNT_CONNECT || rc == CURLE_COULDNT_RESOLVE_HOST ||
        rc == CURLE_OPERATION_TIMEDOUT)
        c->need_net = 1;
}

/* ---- poll ------------------------------------------------------------- */

static size_t poll_write(char *p, size_t sz, size_t nm, void *ud)
{
    net_ctx *c = ud;
    size_t n = sz * nm;
    LOGD("net: poll chunk %zu bytes", n);
    if (c->body_len + n > NET_BODY_MAX) {
        c->abort_reason = AB_TOOBIG;
        return 0;
    }
    if (c->body_len + n + 1 > c->body_cap) {
        size_t cap = c->body_cap ? c->body_cap : 16 * 1024;
        while (cap < c->body_len + n + 1)
            cap *= 2;
        char *nb = realloc(c->body, cap);
        if (!nb)
            return 0;
        c->body = nb;
        c->body_cap = cap;
    }
    memcpy(c->body + c->body_len, p, n);
    c->body_len += n;
    c->body[c->body_len] = '\0';
    return n;
}

static size_t poll_header(char *p, size_t sz, size_t nm, void *ud)
{
    net_ctx *c = ud;
    size_t n = sz * nm;
    if (n >= 5 && strncmp(p, "HTTP/", 5) == 0) {
        c->hdr_etag[0] = '\0'; /* new response */
    } else if (n > 5 && strncasecmp(p, "ETag:", 5) == 0) {
        const char *v = p + 5, *e = p + n;
        while (v < e && (*v == ' ' || *v == '\t'))
            v++;
        while (e > v && (e[-1] == '\r' || e[-1] == '\n' || e[-1] == ' ' || e[-1] == '\t'))
            e--;
        size_t l = (size_t)(e - v);
        if (l < sizeof c->hdr_etag) {
            memcpy(c->hdr_etag, v, l);
            c->hdr_etag[l] = '\0';
        }
    }
    return n;
}

static int poll_once(net_ctx *c)
{
    CURL *h = new_handle(c, "/api/state");
    if (!h) {
        snprintf(c->err, sizeof c->err, "curl_easy_init failed");
        return R_FAIL;
    }
    struct curl_slist *hd = NULL;
    char inm[160];
    if (c->etag[0]) {
        snprintf(inm, sizeof inm, "If-None-Match: %s", c->etag);
        hd = curl_slist_append(hd, inm);
    }
    c->body_len = 0;
    c->hdr_etag[0] = '\0';
    curl_easy_setopt(h, CURLOPT_HTTPHEADER, hd);
    curl_easy_setopt(h, CURLOPT_TIMEOUT, NET_POLL_TIMEOUT);
    curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, poll_write);
    curl_easy_setopt(h, CURLOPT_WRITEDATA, c);
    curl_easy_setopt(h, CURLOPT_HEADERFUNCTION, poll_header);
    curl_easy_setopt(h, CURLOPT_HEADERDATA, c);

    LOGD("net: GET %s/api/state%s%s", c->cfg.server_url, c->etag[0] ? " If-None-Match: " : "", c->etag);
    CURLcode rc = curl_easy_perform(h);
    long code = 0;
    curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(h);
    curl_slist_free_all(hd);

    if (c->abort_reason == AB_STOP)
        return R_STOPPED;
    if (rc != CURLE_OK) {
        if (c->abort_reason == AB_TOOBIG)
            snprintf(c->err, sizeof c->err, "body over %d KB", NET_BODY_MAX / 1024);
        else
            curl_fail(c, rc);
        return R_FAIL;
    }
    if (code == 304) {
        LOGD("net: poll 304 not modified (%s)", c->etag);
        touch_ok(c);
        set_conn(c, CONN_LIVE, NULL);
        return R_OK;
    }
    if (code != 200) {
        snprintf(c->err, sizeof c->err, "HTTP %ld", code);
        return R_FAIL;
    }
    LOGD("net: poll 200, %zu bytes, ETag %s", c->body_len, c->hdr_etag);
    char perr[96];
    dash_state *st = state_parse(c->body ? c->body : "", c->body_len, perr, sizeof perr);
    if (!st) {
        snprintf(c->err, sizeof c->err, "bad state: %s", perr);
        return R_FAIL;
    }
    snprintf(c->etag, sizeof c->etag, "%s", c->hdr_etag);
    publish(c, st);
    return R_OK;
}

/* ---- SSE -------------------------------------------------------------- */

static void sse_event(void *ud, const char *event, const char *data, size_t len, const char *id)
{
    net_ctx *c = ud;
    LOGD("net: sse event '%s' id '%s' %zu bytes", event, id, len);
    if (strcmp(event, "state") != 0)
        return;
    char perr[96];
    dash_state *st = state_parse(data, len, perr, sizeof perr);
    if (!st) {
        LOGW("net: bad state event (id %s): %s", id, perr);
        return;
    }
    snprintf(c->good_id, sizeof c->good_id, "%s", id ? id : "");
    c->got_state = 1;
    publish(c, st);
}

static size_t sse_write(char *p, size_t sz, size_t nm, void *ud)
{
    net_ctx *c = ud;
    size_t n = sz * nm;
    if (!c->status_checked) {
        c->status_checked = 1;
        curl_easy_getinfo(c->h, CURLINFO_RESPONSE_CODE, &c->http_code);
        if (c->http_code != 200) {
            c->abort_reason = AB_STATUS;
            return 0;
        }
        c->got_200 = 1;
        c->got_200_mono = mono_now();
        touch_ok(c);
        set_conn(c, CONN_LIVE, NULL);
    }
    c->last_byte_mono = mono_now();
    touch_ok(c);
    LOGD("net: sse chunk %zu bytes", n);
    if (sse_feed(c->sp, p, n) < 0) {
        c->abort_reason = AB_SSE;
        return 0;
    }
    return n;
}

static int sse_once(net_ctx *c)
{
    CURL *h = new_handle(c, "/api/events");
    if (!h) {
        snprintf(c->err, sizeof c->err, "curl_easy_init failed");
        return R_FAIL;
    }
    c->h = h;
    c->status_checked = 0;
    c->got_200 = 0;
    c->got_state = 0;
    c->http_code = 0;
    c->last_byte_mono = mono_now();
    sse_reset(c->sp);

    struct curl_slist *hd = NULL;
    hd = curl_slist_append(hd, "Accept: text/event-stream");
    hd = curl_slist_append(hd, "Cache-Control: no-cache");
    char lei[300];
    const char *last = c->good_id;
    if (*last) {
        snprintf(lei, sizeof lei, "Last-Event-ID: %s", last);
        hd = curl_slist_append(hd, lei);
    }
    curl_easy_setopt(h, CURLOPT_HTTPHEADER, hd);
    curl_easy_setopt(h, CURLOPT_TIMEOUT, 0L);
    curl_easy_setopt(h, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(h, CURLOPT_LOW_SPEED_TIME, (long)c->cfg.sse_timeout_sec);
    curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, sse_write);
    curl_easy_setopt(h, CURLOPT_WRITEDATA, c);

    set_conn(c, CONN_CONNECTING, NULL);
    LOGD("net: GET %s/api/events%s%s", c->cfg.server_url, *last ? " Last-Event-ID: " : "", last);
    CURLcode rc = curl_easy_perform(h);
    if (!c->status_checked)
        curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &c->http_code);
    curl_easy_cleanup(h);
    curl_slist_free_all(hd);
    c->h = NULL;

    switch (c->abort_reason) {
    case AB_STOP:
        return R_STOPPED;
    case AB_FORCE:
        LOGI("net: reconnect forced");
        return R_FORCED;
    case AB_TIMEOUT:
        snprintf(c->err, sizeof c->err, "timeout: no data for %d s", c->cfg.sse_timeout_sec);
        c->need_net = 1;
        return R_FAIL;
    case AB_STATUS:
        snprintf(c->err, sizeof c->err, "HTTP %ld", c->http_code);
        return R_FAIL;
    case AB_SSE:
        snprintf(c->err, sizeof c->err, "SSE event too large");
        return R_FAIL;
    default:
        break;
    }
    if (rc != CURLE_OK) {
        curl_fail(c, rc);
    } else if (!c->status_checked && c->http_code != 200) {
        snprintf(c->err, sizeof c->err, "HTTP %ld", c->http_code);
    } else {
        snprintf(c->err, sizeof c->err, "stream closed by server");
    }
    return R_FAIL;
}

/* ---- image worker ------------------------------------------------------ */

/* Runs beside the state worker. Never touches need_net, conn or force:
 * those belong to the state worker. */
typedef struct {
    shared_t *sh;
    char server_url[sizeof ((pbm_config *)0)->server_url];
    char have_src[256]; /* src of the last image handed to the UI */
    char fail_src[256]; /* src the backoff below applies to, "" = none */
    double backoff, retry_at;
    unsigned rnd;

    /* per request */
    CURL *h;
    char errbuf[CURL_ERROR_SIZE];
    int abort_reason;
    int status_checked;
    long http_code;
    int hdr_w, hdr_h;   /* X-Image-Width/Height, 0 = not sent, IMG_HDR_BAD = invalid */
    unsigned char *buf; /* malloc(cap) */
    size_t len, cap;
} img_ctx;

static int img_xferinfo(void *ud, curl_off_t dlt, curl_off_t dln, curl_off_t ult, curl_off_t uln)
{
    (void)dlt; (void)dln; (void)ult; (void)uln;
    img_ctx *c = ud;
    pthread_mutex_lock(&c->sh->mu);
    int stop = c->sh->stop;
    pthread_mutex_unlock(&c->sh->mu);
    if (stop) {
        c->abort_reason = AB_STOP;
        return 1;
    }
    return 0;
}

static size_t img_header(char *p, size_t sz, size_t nm, void *ud)
{
    img_ctx *c = ud;
    size_t n = sz * nm;
    if (n >= 5 && strncmp(p, "HTTP/", 5) == 0) {
        c->hdr_w = c->hdr_h = 0; /* new response */
    } else {
        img_header_dim(p, n, "X-Image-Width", &c->hdr_w);
        img_header_dim(p, n, "X-Image-Height", &c->hdr_h);
    }
    return n;
}

static size_t img_write(char *p, size_t sz, size_t nm, void *ud)
{
    img_ctx *c = ud;
    size_t n = sz * nm;
    if (!c->status_checked) {
        c->status_checked = 1;
        curl_easy_getinfo(c->h, CURLINFO_RESPONSE_CODE, &c->http_code);
        if (c->http_code != 200) {
            c->abort_reason = AB_STATUS;
            return 0;
        }
    }
    if (n > c->cap - c->len) {
        c->abort_reason = AB_TOOBIG;
        return 0;
    }
    memcpy(c->buf + c->len, p, n);
    c->len += n;
    return n;
}

/* Download src (w x h). Returns R_OK with *out set, R_STOPPED, or R_FAIL
 * with a message in err. */
static int img_fetch(img_ctx *c, const char *src, int w, int h, pbm_image **out, char *err,
                     size_t errn)
{
    *out = NULL;
    if (!img_dims_ok(w, h)) {
        snprintf(err, errn, "image too large");
        return R_FAIL;
    }
    c->cap = (size_t)w * (size_t)h;
    c->buf = malloc(c->cap);
    if (!c->buf) {
        snprintf(err, errn, "out of memory for %dx%d image", w, h);
        return R_FAIL;
    }
    char url[512];
    snprintf(url, sizeof url, "%s%s", c->server_url, src);
    CURL *hd = curl_easy_init();
    if (!hd) {
        free(c->buf);
        c->buf = NULL;
        snprintf(err, errn, "curl_easy_init failed");
        return R_FAIL;
    }
    c->h = hd;
    c->len = 0;
    c->errbuf[0] = '\0';
    c->abort_reason = AB_NONE;
    c->status_checked = 0;
    c->http_code = 0;
    c->hdr_w = c->hdr_h = 0;
    curl_easy_setopt(hd, CURLOPT_URL, url);
    curl_easy_setopt(hd, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(hd, CURLOPT_CONNECTTIMEOUT, NET_CONNECT_TIMEOUT);
    curl_easy_setopt(hd, CURLOPT_TIMEOUT, IMG_TIMEOUT);
    curl_easy_setopt(hd, CURLOPT_USERAGENT, NET_UA);
    curl_easy_setopt(hd, CURLOPT_ERRORBUFFER, c->errbuf);
    curl_easy_setopt(hd, CURLOPT_FOLLOWLOCATION, 0L);
#if LIBCURL_VERSION_NUM >= 0x075500 /* 7.85.0 */
    curl_easy_setopt(hd, CURLOPT_PROTOCOLS_STR, "http");
#else
    curl_easy_setopt(hd, CURLOPT_PROTOCOLS, (long)CURLPROTO_HTTP);
#endif
    curl_easy_setopt(hd, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(hd, CURLOPT_XFERINFOFUNCTION, img_xferinfo);
    curl_easy_setopt(hd, CURLOPT_XFERINFODATA, c);
    curl_easy_setopt(hd, CURLOPT_HEADERFUNCTION, img_header);
    curl_easy_setopt(hd, CURLOPT_HEADERDATA, c);
    curl_easy_setopt(hd, CURLOPT_WRITEFUNCTION, img_write);
    curl_easy_setopt(hd, CURLOPT_WRITEDATA, c);

    LOGD("img: GET %s (%dx%d)", url, w, h);
    CURLcode rc = curl_easy_perform(hd);
    if (!c->status_checked)
        curl_easy_getinfo(hd, CURLINFO_RESPONSE_CODE, &c->http_code);
    curl_easy_cleanup(hd);
    c->h = NULL;

    int r = R_FAIL;
    if (c->abort_reason == AB_STOP) {
        r = R_STOPPED;
    } else if (c->abort_reason == AB_STATUS) {
        snprintf(err, errn, "HTTP %ld", c->http_code);
    } else if (c->abort_reason == AB_TOOBIG) {
        snprintf(err, errn, "image is over %zu bytes, expected %zu", c->cap, c->cap);
    } else if (rc != CURLE_OK) {
        snprintf(err, errn, "%s", c->errbuf[0] ? c->errbuf : curl_easy_strerror(rc));
        size_t l = strlen(err);
        if (l && err[l - 1] == '\n')
            err[l - 1] = '\0';
    } else if (c->http_code != 200) { /* no body: the write callback never ran */
        snprintf(err, errn, "HTTP %ld", c->http_code);
    } else if (img_check(c->len, w, h, c->hdr_w, c->hdr_h, err, errn) == 0) {
        pbm_image *img = malloc(sizeof *img);
        if (!img) {
            snprintf(err, errn, "out of memory");
        } else {
            snprintf(img->src, sizeof img->src, "%s", src);
            img->w = w;
            img->h = h;
            img->px = c->buf;
            c->buf = NULL;
            *out = img;
            r = R_OK;
        }
    }
    free(c->buf);
    c->buf = NULL;
    return r;
}

/* Clear img_err (sh->mu held); a seq bump only when it was set. */
static void img_err_clear_locked(shared_t *sh)
{
    if (!sh->img_err[0])
        return;
    sh->img_err[0] = '\0';
    sh->seq++;
    pthread_cond_broadcast(&sh->cv);
}

/* Wait for a src to fetch (copied into src/w/h) and for net_ok.
 * Clears img_err when there is no map any more and when a fetch starts
 * for another src than the one that failed, so an old error never shows
 * for the new map. Returns 1 on stop. */
static int img_wait_want(img_ctx *c, char *src, size_t srcn, int *w, int *h)
{
    shared_t *sh = c->sh;
    pthread_mutex_lock(&sh->mu);
    for (;;) {
        if (sh->stop)
            break;
        const char *want = sh->img_want;
        if (!want[0])
            img_err_clear_locked(sh);
        if (!want[0] || strcmp(want, c->have_src) == 0) {
            shared_timedwait(sh, IMG_IDLE_WAIT);
            continue;
        }
        if (strcmp(want, c->fail_src) == 0) {
            double rem = c->retry_at - mono_now();
            if (rem > 0) {
                shared_timedwait(sh, rem);
                continue;
            }
        }
        if (!sh->net_ok) { /* the state worker asks the UI for Wi-Fi */
            shared_timedwait(sh, NET_WAIT_NET_STEP);
            continue;
        }
        if (strcmp(want, c->fail_src) != 0)
            img_err_clear_locked(sh);
        snprintf(src, srcn, "%s", want);
        *w = sh->img_want_w;
        *h = sh->img_want_h;
        break;
    }
    int s = sh->stop;
    pthread_mutex_unlock(&sh->mu);
    return s;
}

static void *img_thread(void *arg)
{
    img_ctx *c = arg;
    shared_t *sh = c->sh;
    char src[256], err[128];
    int w, h;

    LOGI("img: worker start");
    while (!img_wait_want(c, src, sizeof src, &w, &h)) {
        if (strcmp(src, c->fail_src) != 0) { /* a new src: no backoff */
            c->fail_src[0] = '\0';
            c->backoff = 0;
        }
        double t0 = mono_now();
        pbm_image *img = NULL;
        err[0] = '\0';
        int r = img_fetch(c, src, w, h, &img, err, sizeof err);
        if (r == R_STOPPED)
            break;
        if (r == R_OK) {
            pthread_mutex_lock(&sh->mu);
            if (sh->img_pending)
                LOGD("img: dropping untaken image %s", sh->img_pending->src);
            img_free(sh->img_pending);
            sh->img_pending = img; /* the UI owns it once taken */
            sh->img_err[0] = '\0';
            sh->seq++;
            pthread_cond_broadcast(&sh->cv);
            pthread_mutex_unlock(&sh->mu);
            snprintf(c->have_src, sizeof c->have_src, "%s", src);
            c->fail_src[0] = '\0';
            c->backoff = 0;
            LOGI("img: got %s %dx%d in %.1f s", src, w, h, mono_now() - t0);
            continue;
        }
        pthread_mutex_lock(&sh->mu);
        if (strcmp(sh->img_err, err) != 0) {
            snprintf(sh->img_err, sizeof sh->img_err, "%s", err);
            sh->seq++;
            pthread_cond_broadcast(&sh->cv);
        }
        pthread_mutex_unlock(&sh->mu);
        snprintf(c->fail_src, sizeof c->fail_src, "%s", src);
        c->backoff = next_backoff(c->backoff, NET_BACKOFF_MIN, NET_BACKOFF_MAX);
        double wait = jitter(&c->rnd, c->backoff);
        c->retry_at = mono_now() + wait;
        LOGW("img: %s error: %s, retry in %.1f s", src, err, wait);
    }
    LOGI("img: worker end");
    free(c);
    return NULL;
}

/* Start the image worker; on failure log it and report it in img_err. */
static int img_start(net_ctx *n, pthread_t *th)
{
    img_ctx *c = calloc(1, sizeof *c);
    if (c) {
        c->sh = n->sh;
        snprintf(c->server_url, sizeof c->server_url, "%s", n->cfg.server_url);
        c->rnd = n->rnd ^ 0x9e3779b9u;
        if (pthread_create(th, NULL, img_thread, c) == 0)
            return 0;
        free(c);
    }
    LOGE("img: worker did not start");
    pthread_mutex_lock(&n->sh->mu);
    snprintf(n->sh->img_err, sizeof n->sh->img_err, "image worker did not start");
    n->sh->seq++;
    pthread_cond_broadcast(&n->sh->cv);
    pthread_mutex_unlock(&n->sh->mu);
    return -1;
}

/* ---- thread ----------------------------------------------------------- */

static void *net_thread(void *arg)
{
    net_ctx *c = arg;
    double backoff = 0;
    int poll = c->cfg.mode == MODE_POLL, poll_live = 0;

    LOGI("net: worker start, %s %s", poll ? "poll" : "sse", c->cfg.server_url);
    pthread_t img_th;
    int img_ok = img_start(c, &img_th) == 0;
    for (;;) {
        if (gate_net(c))
            break;
        int r;
        double base;
        if (poll) {
            if (!poll_live) /* stay LIVE between good polls */
                set_conn(c, CONN_CONNECTING, NULL);
            r = poll_once(c);
            poll_live = r == R_OK;
            base = NET_BACKOFF_MIN;
        } else {
            r = sse_once(c);
            /* Reset only after a stream that was useful: it brought a
             * state or stayed up a while. A 200 that closes at once (or a
             * repeating oversize event) keeps backing off. */
            if (c->got_state ||
                (c->got_200 && mono_now() - c->got_200_mono >= NET_STREAM_OK_SEC))
                backoff = 0;
            long rms = sse_retry_ms(c->sp);
            base = rms > 0 ? rms / 1000.0 : NET_BACKOFF_MIN;
        }
        if (r == R_STOPPED)
            break;
        if (r == R_FORCED)
            continue;
        double wait;
        if (r == R_OK) {
            backoff = 0;
            wait = c->cfg.poll_interval_sec; /* only poll mode gets here */
        } else {
            double cap = poll ? (c->cfg.poll_interval_sec > NET_BACKOFF_MAX ? c->cfg.poll_interval_sec
                                                                             : NET_BACKOFF_MAX)
                              : NET_BACKOFF_MAX;
            backoff = next_backoff(backoff, base, cap);
            wait = jitter(&c->rnd, backoff);
            if (c->need_net)
                set_need_net(c);
            char msg[128];
            snprintf(msg, sizeof msg, "%s", c->err);
            set_conn(c, CONN_RETRY, msg);
            LOGI("net: retry in %.1f s", wait);
        }
        if (wait_for(c, wait))
            break;
    }
    if (img_ok)
        pthread_join(img_th, NULL); /* stop is set: it ends within ~1 s */
    set_conn(c, CONN_STOPPED, NULL);
    LOGI("net: worker end");
    sse_free(c->sp);
    free(c->body);
    free(c);
    return NULL;
}

int net_start(shared_t *sh, const pbm_config *cfg, pthread_t *th)
{
    net_ctx *c = calloc(1, sizeof *c);
    if (!c)
        return -1;
    c->sh = sh;
    c->cfg = *cfg;
    if (c->cfg.sse_timeout_sec < 1)
        c->cfg.sse_timeout_sec = 1;
    if (c->cfg.poll_interval_sec < 1)
        c->cfg.poll_interval_sec = 1;
    /* drop a trailing '/' so path joins stay clean */
    size_t l = strlen(c->cfg.server_url);
    while (l > 0 && c->cfg.server_url[l - 1] == '/')
        c->cfg.server_url[--l] = '\0';
    c->rnd = (unsigned)time(NULL) ^ (unsigned)(size_t)c;
    c->sp = sse_new(sse_event, c, NET_BODY_MAX);
    if (!c->sp) {
        free(c);
        return -1;
    }
    pthread_mutex_lock(&sh->mu);
    c->net_gen_seen = sh->net_gen;
    sh->stop = 0;
    pthread_mutex_unlock(&sh->mu);
    if (pthread_create(th, NULL, net_thread, c) != 0) {
        LOGE("net: pthread_create failed");
        sse_free(c->sp);
        free(c);
        return -1;
    }
    return 0;
}

void net_stop(shared_t *sh, pthread_t th)
{
    pthread_mutex_lock(&sh->mu);
    sh->stop = 1;
    pthread_cond_broadcast(&sh->cv);
    pthread_mutex_unlock(&sh->mu);
    pthread_join(th, NULL);
}
