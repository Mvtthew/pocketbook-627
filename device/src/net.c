/* net.c: network worker thread. Polls GET /api/state?page=<shown page>
 * (protocol.md *Polling*): one ETag and one last-ok time per page, the
 * shown page's period between polls, a fetch at once on a switch to a page
 * whose last 200/304 is at least one period old. Publishes parsed states
 * into shared_t.
 * A second thread (the image worker, started and joined by the first)
 * downloads the map image named in shared_t.img_want (set by the UI for the
 * shown page) on its own connection (protocol.md `GET /api/map.gray`),
 * and, before that, the replay strip named in shared_t.rep_want (set by the
 * UI on a tap; protocol.md `GET /api/radar/replay.gray`).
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
#include "replay.h"
#include "state.h"

#define NET_UA "pbmonitor/0.1"
#define NET_BODY_MAX (256 * 1024)
#define NET_CONNECT_TIMEOUT 10L
#define NET_POLL_TIMEOUT 20L
#define NET_BACKOFF_MIN 5.0
#define NET_BACKOFF_MAX 60.0
#define NET_WAIT_NET_STEP 2.0
#define IMG_TIMEOUT 60L
#define REP_TIMEOUT 60L /* the UI gives up after RP_LOAD_TIMEOUT_SEC and cancels */
#define IMG_IDLE_WAIT 60.0 /* re-check period while there is nothing to fetch */
/* Longest single cv wait for the next poll. The cv counts CLOCK_MONOTONIC,
 * which stops while the device is suspended; due times are BOOTTIME
 * (mono_now), so re-check at least this often (the UI also nudges the
 * worker after a wake). */
#define NET_WAIT_SLICE 60.0

/* Result of one attempt. */
enum { R_OK, R_FAIL, R_STOPPED };

/* Why a callback aborted the transfer. */
enum { AB_NONE, AB_STOP, AB_STATUS, AB_TOOBIG, AB_CANCEL, AB_HDR, AB_NOMEM };

/* Result of a replay fetch the UI no longer wants (no error, no retry). */
#define R_CANCELLED 3

/* What the worker knows about one page. */
typedef struct {
    char id[65];
    char etag[128];  /* last ETag for GET ?page=<id>, "" = none */
    int refresh_sec; /* the page's refreshSec from the last 200, 0 = none */
    double ok_mono;  /* last 200 (any page) or 304 (this page); 0 = never */
    time_t ok_wall;
} page_slot;

typedef struct {
    shared_t *sh;
    pbm_config cfg;
    unsigned net_gen_seen;
    unsigned rnd;

    /* pages of the last parsed 200, in document order */
    page_slot pages[PBM_MAX_PAGES];
    int n_pages;
    /* requests without a page, or for a page the document does not have
     * (the server then sends the global ETag) */
    page_slot nopage;
    char shown[65];         /* sh->shown_page as last seen */
    unsigned page_gen_seen; /* sh->page_gen as last seen */
    long long pub_version;  /* version of the last published state */
    int published;

    /* per request */
    char errbuf[CURL_ERROR_SIZE];
    char err[128];
    int abort_reason;
    int need_net; /* the failure looks like a network problem */
    char hdr_etag[128]; /* ETag of the current response */
    char *body;
    size_t body_len, body_cap;
} net_ctx;

/* ---- pages -------------------------------------------------------------- */

/* The slot for page id: its entry, or `nopage` when there is none ("" or a
 * page the last document did not have). */
static page_slot *slot_for(net_ctx *c, const char *id)
{
    for (int i = 0; *id && i < c->n_pages; i++)
        if (strcmp(c->pages[i].id, id) == 0)
            return &c->pages[i];
    return &c->nopage;
}

static int shown_period(net_ctx *c)
{
    return config_page_period(&c->cfg, slot_for(c, c->shown)->refresh_sec);
}

/* Mono time the shown page is due; 0 when it was never fetched. */
static double shown_due(net_ctx *c)
{
    const page_slot *s = slot_for(c, c->shown);
    return s->ok_mono > 0 ? s->ok_mono + shown_period(c) : 0;
}

/* A 200 for page `page`: the whole document is current. Rebuild the table
 * from st (keeping the ETags of pages that are still there), mark every page
 * ok now and store `etag` for `page`. Returns 1 when that page's ETag
 * changed (or there was none). */
static int pages_took_200(net_ctx *c, const dash_state *st, const char *page, const char *etag)
{
    double now = mono_now();
    time_t wall = time(NULL);
    page_slot old[PBM_MAX_PAGES];
    int n_old = c->n_pages;
    memcpy(old, c->pages, sizeof old);
    c->n_pages = 0;
    for (int i = 0; i < st->n_pages && i < PBM_MAX_PAGES; i++) {
        page_slot *s = &c->pages[c->n_pages++];
        memset(s, 0, sizeof *s);
        snprintf(s->id, sizeof s->id, "%s", st->pages[i].id);
        for (int j = 0; j < n_old; j++)
            if (strcmp(old[j].id, s->id) == 0)
                snprintf(s->etag, sizeof s->etag, "%s", old[j].etag);
        s->refresh_sec = st->pages[i].refresh_sec;
        s->ok_mono = now;
        s->ok_wall = wall;
    }
    c->nopage.ok_mono = now;
    c->nopage.ok_wall = wall;
    page_slot *s = slot_for(c, page);
    int changed = !s->etag[0] || strcmp(s->etag, etag) != 0;
    snprintf(s->etag, sizeof s->etag, "%s", etag);
    return changed;
}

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

/* With mu held: follow a page switch (sh->page_gen) and copy the shown
 * page's last-ok times into sh->last_ok_*. */
static void sync_shown_locked(net_ctx *c)
{
    shared_t *sh = c->sh;
    if (sh->page_gen != c->page_gen_seen) {
        c->page_gen_seen = sh->page_gen;
        snprintf(c->shown, sizeof c->shown, "%s", sh->shown_page);
        const page_slot *s = slot_for(c, c->shown);
        if (s->ok_mono > 0)
            LOGI("net: page '%s' shown, last ok %.0f s ago, period %d s", c->shown,
                 mono_now() - s->ok_mono, shown_period(c));
        else
            LOGI("net: page '%s' shown, never fetched, period %d s", c->shown, shown_period(c));
    }
    const page_slot *s = slot_for(c, c->shown);
    sh->last_ok_wall = s->ok_wall;
    sh->last_ok_mono = s->ok_mono;
}

/* Hand a new state to the UI (takes ownership of st). page: the page it was
 * fetched for; page_changed: that page's ETag changed. */
static void publish(net_ctx *c, dash_state *st, const char *page, int page_changed)
{
    shared_t *sh = c->sh;
    /* log before the handoff: after the unlock the UI may free st */
    LOGI("net: state v=%lld pages=%d widgets=%d (page '%s'%s)", st->version, st->n_pages,
         st->n_widgets_all, page, page_changed ? " changed" : "");
    if (st->n_pages_total > st->n_pages)
        LOGW("net: %d pages in the document, only the first %d kept", st->n_pages_total,
             st->n_pages);
    for (int i = 0; i < st->n_pages; i++)
        if (st->pages[i].n_widgets_total > st->pages[i].n_widgets)
            LOGW("net: page '%s' has %d widgets, only the first %d kept", st->pages[i].id,
                 st->pages[i].n_widgets_total, st->pages[i].n_widgets);
    c->pub_version = st->version;
    c->published = 1;
    pthread_mutex_lock(&sh->mu);
    if (sh->pending) {
        LOGD("net: dropping untaken state v=%lld", sh->pending->version);
        state_free(sh->pending);
        /* the untaken one may have changed the shown page: keep that */
        page_changed |= sh->pending_page_changed && strcmp(sh->pending_page, page) == 0;
    }
    sh->pending = st;
    snprintf(sh->pending_page, sizeof sh->pending_page, "%s", page);
    sh->pending_page_changed = page_changed;
    if (sh->conn != CONN_LIVE)
        LOGI("net: %s -> LIVE", conn_state_name(sh->conn));
    sh->conn = CONN_LIVE;
    sh->err[0] = '\0';
    sync_shown_locked(c);
    sh->seq++;
    pthread_cond_broadcast(&sh->cv);
    pthread_mutex_unlock(&sh->mu);
}

static int conn_is(net_ctx *c, conn_state st)
{
    pthread_mutex_lock(&c->sh->mu);
    int r = c->sh->conn == st;
    pthread_mutex_unlock(&c->sh->mu);
    return r;
}

static void set_need_net(net_ctx *c)
{
    pthread_mutex_lock(&c->sh->mu);
    c->sh->need_net = 1;
    pthread_cond_broadcast(&c->sh->cv);
    pthread_mutex_unlock(&c->sh->mu);
}

/* Sleep on the cv until the next poll: until retry_at (mono) when it is
 * > 0 (backoff), else until the shown page is due. A page switch moves the
 * due time to the new page's. Returns early on stop or force. Returns 1 if
 * stop. */
static int wait_next(net_ctx *c, double retry_at)
{
    shared_t *sh = c->sh;
    pthread_mutex_lock(&sh->mu);
    sync_shown_locked(c);
    while (!sh->stop && !sh->force) {
        double until = retry_at > 0 ? retry_at : shown_due(c);
        double rem = until - mono_now();
        if (rem <= 0)
            break;
        sh->wait_due = retry_at > 0 ? 0 : until;
        shared_timedwait(sh, rem < NET_WAIT_SLICE ? rem : NET_WAIT_SLICE);
        sync_shown_locked(c);
    }
    sh->wait_due = 0;
    int s = sh->stop;
    pthread_mutex_unlock(&sh->mu);
    return s;
}

/* Wait for net_ok (or stop); reload the resolver when net_gen moved.
 * Clears force (the attempt that follows serves it) and copies the shown
 * page into `page`. Returns 1 if stop. */
static int gate_net(net_ctx *c, char *page, size_t pagen)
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
            sync_shown_locked(c); /* a page switch: that page's last-ok times */
        }
    }
    if (sh->net_gen != c->net_gen_seen) {
        c->net_gen_seen = sh->net_gen;
        reload = 1;
    }
    sh->force = 0;
    sync_shown_locked(c);
    snprintf(page, pagen, "%s", c->shown);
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
    int stop = c->sh->stop;
    pthread_mutex_unlock(&c->sh->mu);
    if (stop) {
        c->abort_reason = AB_STOP;
        return 1;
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

/* "/api/state" or "/api/state?page=<id, percent-encoded>". */
static void state_path(char *buf, size_t n, const char *page)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t o = (size_t)snprintf(buf, n, "/api/state%s", *page ? "?page=" : "");
    for (const unsigned char *p = (const unsigned char *)page; *p && o + 4 < n; p++) {
        if ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') ||
            *p == '-' || *p == '_' || *p == '.' || *p == '~') {
            buf[o++] = (char)*p;
        } else {
            buf[o++] = '%';
            buf[o++] = hex[*p >> 4];
            buf[o++] = hex[*p & 15];
        }
    }
    buf[o] = '\0';
}

/* One GET /api/state for `page` ("" = no page). */
static int poll_once(net_ctx *c, const char *page)
{
    char path[256];
    state_path(path, sizeof path, page);
    CURL *h = new_handle(c, path);
    if (!h) {
        snprintf(c->err, sizeof c->err, "curl_easy_init failed");
        return R_FAIL;
    }
    char etag[128];
    snprintf(etag, sizeof etag, "%s", slot_for(c, page)->etag);
    struct curl_slist *hd = NULL;
    char inm[160];
    if (etag[0]) {
        snprintf(inm, sizeof inm, "If-None-Match: %s", etag);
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

    LOGD("net: GET %s%s%s%s", c->cfg.server_url, path, etag[0] ? " If-None-Match: " : "", etag);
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
        LOGD("net: poll 304 not modified (page '%s', %s)", page, etag);
        page_slot *s = slot_for(c, page);
        s->ok_mono = mono_now();
        s->ok_wall = time(NULL);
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
    int changed = pages_took_200(c, st, page, c->hdr_etag);
    if (c->published && st->version == c->pub_version) {
        /* same version = same document (protocol.md *Version numbers*) */
        LOGD("net: poll 200 with the published version %lld, nothing to hand over", st->version);
        state_free(st);
        set_conn(c, CONN_LIVE, NULL);
    } else {
        publish(c, st, page, changed);
    }
    return R_OK;
}

/* ---- image worker ------------------------------------------------------ */

/* Runs beside the state worker. Never touches conn or force: those belong
 * to the state worker. Sets need_net only while a replay waits for Wi-Fi. */
typedef struct {
    shared_t *sh;
    char server_url[sizeof ((pbm_config *)0)->server_url];
    char have_src[256]; /* src of the last image handed to the UI */
    char fail_src[256]; /* src the backoff below applies to, "" = none */
    double backoff, retry_at;
    unsigned rnd;
    int gzip;              /* libcurl can decode gzip: send Accept-Encoding */
    unsigned rep_done_gen; /* sh->rep_gen of the last replay request handled */

    /* per request */
    CURL *h;
    char errbuf[CURL_ERROR_SIZE];
    int abort_reason;
    int status_checked;
    long http_code;
    int hdr_w, hdr_h;   /* X-Image-Width/Height, 0 = not sent, IMG_HDR_BAD = invalid */
    unsigned char *buf; /* malloc(cap) */
    size_t len, cap;
    /* replay requests only */
    const char *rep_src; /* the rep_want being fetched; NULL for a map image */
    int rep_w, rep_h;
    int hdr_n;           /* X-Frame-Count, as hdr_w */
    char hdr_err[128];   /* why AB_HDR rejected the headers */
} img_ctx;

static int img_xferinfo(void *ud, curl_off_t dlt, curl_off_t dln, curl_off_t ult, curl_off_t uln)
{
    (void)dlt; (void)dln; (void)ult; (void)uln;
    img_ctx *c = ud;
    pthread_mutex_lock(&c->sh->mu);
    int stop = c->sh->stop;
    int cancel = c->rep_src && strcmp(c->sh->rep_want, c->rep_src) != 0;
    pthread_mutex_unlock(&c->sh->mu);
    if (stop) {
        c->abort_reason = AB_STOP;
        return 1;
    }
    if (cancel) { /* the UI cancelled, or the page was left */
        c->abort_reason = AB_CANCEL;
        return 1;
    }
    return 0;
}

static size_t img_header(char *p, size_t sz, size_t nm, void *ud)
{
    img_ctx *c = ud;
    size_t n = sz * nm;
    if (n >= 5 && strncmp(p, "HTTP/", 5) == 0) {
        c->hdr_w = c->hdr_h = c->hdr_n = 0; /* new response */
    } else {
        img_header_dim(p, n, "X-Image-Width", &c->hdr_w);
        img_header_dim(p, n, "X-Image-Height", &c->hdr_h);
        img_header_dim(p, n, "X-Frame-Count", &c->hdr_n);
    }
    return n;
}

/* Replay: the first body bytes are here, so are the headers. Check them
 * (X-Frame-Count, X-Image-*) and allocate exactly the strip they announce.
 * Returns 0, or -1 with abort_reason set. */
static int rep_alloc(img_ctx *c)
{
    size_t fb = replay_frame_bytes(c->rep_w, c->rep_h);
    size_t want = c->hdr_n >= PBM_REPLAY_MIN_FRAMES && c->hdr_n <= PBM_REPLAY_MAX_FRAMES
                      ? (size_t)c->hdr_n * fb
                      : 0;
    /* want is right whenever the headers are: then only they can fail */
    if (replay_check(want, c->rep_w, c->rep_h, c->hdr_w, c->hdr_h, c->hdr_n, c->hdr_err,
                     sizeof c->hdr_err) != 0) {
        if (!c->hdr_err[0])
            snprintf(c->hdr_err, sizeof c->hdr_err, "bad headers");
        c->abort_reason = AB_HDR;
        return -1;
    }
    c->buf = malloc(want);
    if (!c->buf) {
        c->abort_reason = AB_NOMEM;
        return -1;
    }
    c->cap = want;
    return 0;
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
    if (c->rep_src && !c->buf && rep_alloc(c) != 0)
        return 0;
    if (n > c->cap - c->len) {
        c->abort_reason = AB_TOOBIG;
        return 0;
    }
    memcpy(c->buf + c->len, p, n);
    c->len += n;
    return n;
}

/* GET url into c->buf (set up by the caller; for a replay, allocated by
 * rep_alloc). gzip: send Accept-Encoding: gzip and let curl decode. */
static CURLcode img_get(img_ctx *c, const char *url, long timeout, int gzip)
{
    CURL *hd = curl_easy_init();
    if (!hd) {
        snprintf(c->errbuf, sizeof c->errbuf, "curl_easy_init failed");
        return CURLE_FAILED_INIT;
    }
    c->h = hd;
    c->len = 0;
    c->errbuf[0] = '\0';
    c->hdr_err[0] = '\0';
    c->abort_reason = AB_NONE;
    c->status_checked = 0;
    c->http_code = 0;
    c->hdr_w = c->hdr_h = c->hdr_n = 0;
    curl_easy_setopt(hd, CURLOPT_URL, url);
    curl_easy_setopt(hd, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(hd, CURLOPT_CONNECTTIMEOUT, NET_CONNECT_TIMEOUT);
    curl_easy_setopt(hd, CURLOPT_TIMEOUT, timeout);
    curl_easy_setopt(hd, CURLOPT_USERAGENT, NET_UA);
    curl_easy_setopt(hd, CURLOPT_ERRORBUFFER, c->errbuf);
    curl_easy_setopt(hd, CURLOPT_FOLLOWLOCATION, 0L);
#if LIBCURL_VERSION_NUM >= 0x075500 /* 7.85.0 */
    curl_easy_setopt(hd, CURLOPT_PROTOCOLS_STR, "http");
#else
    curl_easy_setopt(hd, CURLOPT_PROTOCOLS, (long)CURLPROTO_HTTP);
#endif
    if (gzip)
        curl_easy_setopt(hd, CURLOPT_ACCEPT_ENCODING, "gzip");
    curl_easy_setopt(hd, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(hd, CURLOPT_XFERINFOFUNCTION, img_xferinfo);
    curl_easy_setopt(hd, CURLOPT_XFERINFODATA, c);
    curl_easy_setopt(hd, CURLOPT_HEADERFUNCTION, img_header);
    curl_easy_setopt(hd, CURLOPT_HEADERDATA, c);
    curl_easy_setopt(hd, CURLOPT_WRITEFUNCTION, img_write);
    curl_easy_setopt(hd, CURLOPT_WRITEDATA, c);

    CURLcode rc = curl_easy_perform(hd);
    if (!c->status_checked)
        curl_easy_getinfo(hd, CURLINFO_RESPONSE_CODE, &c->http_code);
    curl_easy_cleanup(hd);
    c->h = NULL;
    return rc;
}

/* The curl error of a failed img_get, without a trailing newline. */
static void img_curl_err(img_ctx *c, CURLcode rc, char *err, size_t errn)
{
    snprintf(err, errn, "%s", c->errbuf[0] ? c->errbuf : curl_easy_strerror(rc));
    size_t l = strlen(err);
    if (l && err[l - 1] == '\n')
        err[l - 1] = '\0';
}

/* Download src (w x h) for the widget `owner` (pbm_image.owner). Returns R_OK with *out set, R_STOPPED, or R_FAIL
 * with a message in err. */
static int img_fetch(img_ctx *c, const char *src, const char *owner, int w, int h,
                     pbm_image **out, char *err, size_t errn)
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
    c->rep_src = NULL;
    LOGD("img: GET %s (%dx%d)", url, w, h);
    CURLcode rc = img_get(c, url, IMG_TIMEOUT, 0);

    int r = R_FAIL;
    if (c->abort_reason == AB_STOP) {
        r = R_STOPPED;
    } else if (c->abort_reason == AB_STATUS) {
        snprintf(err, errn, "HTTP %ld", c->http_code);
    } else if (c->abort_reason == AB_TOOBIG) {
        snprintf(err, errn, "image is over %zu bytes, expected %zu", c->cap, c->cap);
    } else if (rc != CURLE_OK) {
        img_curl_err(c, rc, err, errn);
    } else if (c->http_code != 200) { /* no body: the write callback never ran */
        snprintf(err, errn, "HTTP %ld", c->http_code);
    } else if (img_check(c->len, w, h, c->hdr_w, c->hdr_h, err, errn) == 0) {
        pbm_image *img = malloc(sizeof *img);
        if (!img) {
            snprintf(err, errn, "out of memory");
        } else {
            snprintf(img->src, sizeof img->src, "%s", src);
            snprintf(img->owner, sizeof img->owner, "%s", owner);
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

/* Download the replay strip src for a w x h map (protocol.md
 * `GET /api/radar/replay.gray`). Returns R_OK with *out set, R_STOPPED,
 * R_CANCELLED (rep_want changed: no error), or R_FAIL with a message in err. */
static int rep_fetch(img_ctx *c, const char *src, int w, int h, pbm_replay **out, char *err,
                     size_t errn)
{
    *out = NULL;
    if (replay_max_bytes(w, h) == 0) {
        snprintf(err, errn, "bad widget size %dx%d", w, h);
        return R_FAIL;
    }
    char url[512];
    snprintf(url, sizeof url, "%s%s", c->server_url, src);
    c->buf = NULL; /* rep_alloc allocates it once the headers are in */
    c->cap = 0;
    c->rep_src = src;
    c->rep_w = w;
    c->rep_h = h;
    LOGD("rep: GET %s (%dx%d, %s)", url, w, h, c->gzip ? "gzip" : "identity");
    CURLcode rc = img_get(c, url, REP_TIMEOUT, c->gzip);
    c->rep_src = NULL;

    int r = R_FAIL;
    if (c->abort_reason == AB_STOP) {
        r = R_STOPPED;
    } else if (c->abort_reason == AB_CANCEL) {
        r = R_CANCELLED;
    } else if (c->abort_reason == AB_STATUS) {
        snprintf(err, errn, "HTTP %ld", c->http_code);
    } else if (c->abort_reason == AB_HDR) {
        snprintf(err, errn, "%s", c->hdr_err);
    } else if (c->abort_reason == AB_NOMEM) {
        snprintf(err, errn, "out of memory for %d frames", c->hdr_n);
    } else if (c->abort_reason == AB_TOOBIG) {
        snprintf(err, errn, "more than %zu bytes, expected %zu", c->cap, c->cap);
    } else if (rc != CURLE_OK) {
        img_curl_err(c, rc, err, errn);
    } else if (c->http_code != 200) { /* no body: the write callback never ran */
        snprintf(err, errn, "HTTP %ld", c->http_code);
    } else if (replay_check(c->len, w, h, c->hdr_w, c->hdr_h, c->hdr_n, err, errn) == 0) {
        pbm_replay *rp = malloc(sizeof *rp);
        if (!rp) {
            snprintf(err, errn, "out of memory");
        } else {
            snprintf(rp->src, sizeof rp->src, "%s", src);
            rp->w = w;
            rp->h = h;
            rp->n = c->hdr_n;
            rp->frame_bytes = replay_frame_bytes(w, h);
            rp->data = c->buf;
            c->buf = NULL;
            *out = rp;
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

/* What img_wait_want found to do. */
enum { JOB_STOP, JOB_IMG, JOB_REP };

/* Wait for a src to fetch (copied into src/owner/w/h) and for net_ok.
 * A replay request (rep_want set, rep_gen not handled yet) comes first: the
 * user is waiting for it; it has no backoff (a failure is not retried).
 * For a map image: clears img_err when a fetch starts for another src than
 * the one that failed, so an old error never shows for the new map. Leaving
 * the map page (img_want "") keeps img_err and the backoff: back on that
 * page within the backoff, the map shows the error and the UI does not tick
 * fast for an image that is not coming. Returns JOB_STOP on stop, JOB_REP
 * (with *gen = the rep_gen taken) or JOB_IMG. */
static int img_wait_want(img_ctx *c, char *src, size_t srcn, char *owner, size_t ownern, int *w,
                         int *h, unsigned *gen)
{
    shared_t *sh = c->sh;
    int job = JOB_STOP;
    pthread_mutex_lock(&sh->mu);
    for (;;) {
        if (sh->stop)
            break;
        int rep = sh->rep_want[0] && sh->rep_gen != c->rep_done_gen;
        const char *want = sh->img_want;
        int img = want[0] && strcmp(want, c->have_src) != 0;
        if (!rep && !img) {
            shared_timedwait(sh, IMG_IDLE_WAIT);
            continue;
        }
        if (!rep && strcmp(want, c->fail_src) == 0) {
            double rem = c->retry_at - mono_now();
            if (rem > 0) {
                shared_timedwait(sh, rem);
                continue;
            }
        }
        if (!sh->net_ok) {
            /* the state worker asks the UI for Wi-Fi when it polls; a replay
             * cannot wait for that (the state worker may sleep for minutes,
             * Wi-Fi off in deep idle): ask on every step, as gate_net does */
            if (rep) {
                sh->need_net = 1;
                pthread_cond_broadcast(&sh->cv);
            }
            shared_timedwait(sh, NET_WAIT_NET_STEP);
            continue;
        }
        if (rep) {
            sh->rep_busy = 1; /* cleared by img_thread after the fetch */
            snprintf(src, srcn, "%s", sh->rep_want);
            owner[0] = '\0';
            *w = sh->rep_w;
            *h = sh->rep_h;
            *gen = sh->rep_gen;
            job = JOB_REP;
            break;
        }
        if (strcmp(want, c->fail_src) != 0)
            img_err_clear_locked(sh);
        sh->img_busy = 1; /* cleared by img_thread after the fetch */
        snprintf(src, srcn, "%s", want);
        snprintf(owner, ownern, "%s", sh->img_want_owner);
        *w = sh->img_want_w;
        *h = sh->img_want_h;
        job = JOB_IMG;
        break;
    }
    pthread_mutex_unlock(&sh->mu);
    return job;
}

/* One replay request (src, w x h, taken at rep_gen gen). Hands the strip or
 * the error to the UI only while rep_want still names src; a cancel sets
 * nothing. Returns 1 on stop. */
static int rep_job(img_ctx *c, const char *src, int w, int h, unsigned gen)
{
    shared_t *sh = c->sh;
    char err[128] = "";
    double t0 = mono_now();
    pbm_replay *rp = NULL;
    int r = rep_fetch(c, src, w, h, &rp, err, sizeof err);
    pthread_mutex_lock(&sh->mu);
    sh->rep_busy = 0;
    int wanted = strcmp(sh->rep_want, src) == 0;
    /* a repeated request for the same src while it downloaded is answered
     * too, unless the fetch was cancelled (src was unwanted for a moment):
     * then the repeated request is still open and fetched again */
    c->rep_done_gen = (wanted && r != R_CANCELLED) ? sh->rep_gen : gen;
    if (r == R_OK && wanted) {
        replay_free(sh->rep_pending);
        sh->rep_pending = rp; /* the UI owns it once taken */
        rp = NULL;
        sh->rep_err[0] = '\0';
        sh->seq++;
        pthread_cond_broadcast(&sh->cv);
    } else if (r == R_FAIL && wanted) {
        snprintf(sh->rep_err, sizeof sh->rep_err, "%s", err);
        sh->rep_want[0] = '\0'; /* no retry: the user taps again */
        sh->rep_w = sh->rep_h = 0;
        sh->seq++;
        pthread_cond_broadcast(&sh->cv);
    }
    pthread_mutex_unlock(&sh->mu);
    double dt = mono_now() - t0;
    if (r == R_OK && rp) {
        LOGI("rep: %s arrived after a cancel, dropped", src);
        replay_free(rp);
    } else if (r == R_OK) {
        LOGI("rep: got %s %dx%d, %d frames in %.1f s", src, w, h, c->hdr_n, dt);
    } else if (r == R_CANCELLED || (r == R_FAIL && !wanted)) {
        LOGI("rep: %s cancelled after %.1f s", src, dt);
    } else if (r == R_FAIL) {
        LOGW("rep: %s error: %s (after %.1f s, no retry)", src, err, dt);
    }
    return r == R_STOPPED;
}

static void *img_thread(void *arg)
{
    img_ctx *c = arg;
    shared_t *sh = c->sh;
    char src[256], owner[130], err[128];
    int w, h, job;
    unsigned gen = 0;

    LOGI("img: worker start");
    while ((job = img_wait_want(c, src, sizeof src, owner, sizeof owner, &w, &h, &gen)) != JOB_STOP) {
        if (job == JOB_REP) {
            if (rep_job(c, src, w, h, gen))
                break;
            continue;
        }
        if (strcmp(src, c->fail_src) != 0) { /* a new src: no backoff */
            c->fail_src[0] = '\0';
            c->backoff = 0;
        }
        double t0 = mono_now();
        pbm_image *img = NULL;
        err[0] = '\0';
        int r = img_fetch(c, src, owner, w, h, &img, err, sizeof err);
        pthread_mutex_lock(&sh->mu);
        sh->img_busy = 0;
        pthread_mutex_unlock(&sh->mu);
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
        const curl_version_info_data *vi = curl_version_info(CURLVERSION_NOW);
        c->gzip = vi && (vi->features & CURL_VERSION_LIBZ);
        LOGI("rep: libcurl %s, replay strips %s", vi ? vi->version : "?",
             c->gzip ? "with Accept-Encoding: gzip" : "uncompressed (no libz)");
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
    int live = 0;

    LOGI("net: worker start, poll %s", c->cfg.server_url);
    pthread_t img_th;
    int img_ok = img_start(c, &img_th) == 0;
    for (;;) {
        char page[sizeof c->shown];
        if (gate_net(c, page, sizeof page))
            break;
        /* Stay LIVE between good polls, and RETRY (with its error) between
         * failed ones: the header changes only when a fetch succeeds, not
         * twice per retry during an outage. */
        if (!live && !conn_is(c, CONN_RETRY))
            set_conn(c, CONN_CONNECTING, NULL);
        int r = poll_once(c, page);
        if (r == R_STOPPED)
            break;
        live = r == R_OK;
        double retry_at = 0;
        if (r == R_OK) {
            backoff = 0;
        } else {
            double cap = shown_period(c);
            if (cap < NET_BACKOFF_MAX)
                cap = NET_BACKOFF_MAX;
            backoff = next_backoff(backoff, NET_BACKOFF_MIN, cap);
            double wait = jitter(&c->rnd, backoff);
            retry_at = mono_now() + wait;
            if (c->need_net)
                set_need_net(c);
            char msg[128];
            snprintf(msg, sizeof msg, "%s", c->err);
            set_conn(c, CONN_RETRY, msg);
            LOGI("net: retry in %.1f s", wait);
        }
        if (wait_next(c, retry_at))
            break;
    }
    if (img_ok)
        pthread_join(img_th, NULL); /* stop is set: it ends within ~1 s */
    set_conn(c, CONN_STOPPED, NULL);
    LOGI("net: worker end");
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
    /* drop a trailing '/' so path joins stay clean */
    size_t l = strlen(c->cfg.server_url);
    while (l > 0 && c->cfg.server_url[l - 1] == '/')
        c->cfg.server_url[--l] = '\0';
    c->rnd = (unsigned)time(NULL) ^ (unsigned)(size_t)c;
    pthread_mutex_lock(&sh->mu);
    c->net_gen_seen = sh->net_gen;
    /* page_gen_seen != page_gen: the first sync copies shown_page */
    c->page_gen_seen = sh->page_gen - 1;
    sh->stop = 0;
    pthread_mutex_unlock(&sh->mu);
    if (pthread_create(th, NULL, net_thread, c) != 0) {
        LOGE("net: pthread_create failed");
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
