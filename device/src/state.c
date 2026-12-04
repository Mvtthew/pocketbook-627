/* state.c: dashboard state parser. See state.h. */
#include "state.h"

#include "../third_party/cJSON.h"

#include <float.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void set_err(char *err, size_t n, const char *msg)
{
    if (err && n)
        snprintf(err, n, "%s", msg);
}

/* Copy src into dst[n], cutting at a UTF-8 character boundary. */
static void copy_utf8(char *dst, size_t n, const char *src)
{
    if (n == 0)
        return;
    size_t len = src ? strlen(src) : 0;
    if (len >= n) {
        len = n - 1;
        /* src[len] is the first byte left out; if it is a continuation
         * byte, back up so the whole character is left out. */
        while (len > 0 && ((unsigned char)src[len] & 0xC0) == 0x80)
            len--;
    }
    if (len)
        memcpy(dst, src, len);
    dst[len] = '\0';
}

static const char *get_str(const cJSON *obj, const char *key)
{
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(obj, key);
    return cJSON_IsString(it) ? it->valuestring : NULL;
}

static tile_status parse_status(const char *s)
{
    if (!s)
        return ST_UNKNOWN;
    if (strcmp(s, "ok") == 0)
        return ST_OK;
    if (strcmp(s, "warn") == 0)
        return ST_WARN;
    if (strcmp(s, "error") == 0)
        return ST_ERROR;
    return ST_UNKNOWN;
}

/* A JSON number cut to lo..hi before the cast, so huge values stay defined. */
static int int_of(const cJSON *it, int lo, int hi, int dflt)
{
    if (!cJSON_IsNumber(it))
        return dflt;
    double d = it->valuedouble;
    if (d < lo)
        return lo;
    if (d > hi)
        return hi;
    return (int)d;
}

/* w/h: a number, truncated and cut to 1..PBM_MAX_SPAN; anything else 1. */
static int span_of(const cJSON *it)
{
    return int_of(it, 1, PBM_MAX_SPAN, 1);
}

/* shade: a number cut to 0..15; anything else -1 (palette by index). */
static int shade_of(const cJSON *it)
{
    return int_of(it, 0, 15, -1);
}

static float float_of(double d)
{
    if (d > FLT_MAX)
        return FLT_MAX;
    if (d < -FLT_MAX)
        return -FLT_MAX;
    return (float)d;
}

static widget_kind kind_of(const char *type)
{
    if (strcmp(type, "tile") == 0)
        return W_TILE;
    if (strcmp(type, "line") == 0)
        return W_LINE;
    if (strcmp(type, "bar") == 0)
        return W_BAR;
    if (strcmp(type, "donut") == 0)
        return W_DONUT;
    return W_OTHER;
}

/* Line (keep_last=1): the last PBM_MAX_POINTS numeric values of each series.
 * Bar (keep_last=0): the first PBM_MAX_BARS. Non-numbers are skipped. */
static void parse_series(widget_t *d, const cJSON *w, int keep_last)
{
    const cJSON *arr = cJSON_GetObjectItemCaseSensitive(w, "series");
    const cJSON *it;
    cJSON_ArrayForEach(it, arr) {
        if (d->n_series >= PBM_MAX_SERIES)
            break;
        if (!cJSON_IsObject(it))
            continue;
        series_t *s = &d->series[d->n_series++];
        copy_utf8(s->label, sizeof s->label, get_str(it, "label"));
        s->shade = shade_of(cJSON_GetObjectItemCaseSensitive(it, "shade"));
        const cJSON *vals = cJSON_GetObjectItemCaseSensitive(it, "values");
        int count = 0, skip = 0, cap = keep_last ? PBM_MAX_POINTS : PBM_MAX_BARS;
        const cJSON *v;
        if (keep_last) {
            cJSON_ArrayForEach(v, vals)
                count += cJSON_IsNumber(v);
            skip = count > cap ? count - cap : 0;
        }
        cJSON_ArrayForEach(v, vals) {
            if (!cJSON_IsNumber(v))
                continue;
            if (skip > 0) {
                skip--;
                continue;
            }
            if (s->n >= cap)
                break;
            s->v[s->n++] = float_of(v->valuedouble);
        }
    }
    const cJSON *mn = cJSON_GetObjectItemCaseSensitive(w, "min");
    const cJSON *mx = cJSON_GetObjectItemCaseSensitive(w, "max");
    if (cJSON_IsNumber(mn)) {
        d->has_min = 1;
        d->min = float_of(mn->valuedouble);
    }
    if (cJSON_IsNumber(mx)) {
        d->has_max = 1;
        d->max = float_of(mx->valuedouble);
    }
}

static void parse_labels(widget_t *d, const cJSON *w)
{
    const cJSON *it;
    cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(w, "labels")) {
        if (d->n_labels >= PBM_MAX_BARS)
            break;
        /* a non-string counts as "" so the indexes stay aligned */
        copy_utf8(d->labels[d->n_labels], sizeof d->labels[0],
                  cJSON_IsString(it) ? it->valuestring : NULL);
        d->n_labels++;
    }
}

static void parse_segments(widget_t *d, const cJSON *w)
{
    const cJSON *it;
    cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(w, "segments")) {
        if (d->n_segments >= PBM_MAX_SEGMENTS)
            break;
        if (!cJSON_IsObject(it))
            continue;
        segment_t *g = &d->segments[d->n_segments++];
        copy_utf8(g->label, sizeof g->label, get_str(it, "label"));
        g->shade = shade_of(cJSON_GetObjectItemCaseSensitive(it, "shade"));
        const cJSON *v = cJSON_GetObjectItemCaseSensitive(it, "value");
        g->value = cJSON_IsNumber(v) && v->valuedouble > 0 ? float_of(v->valuedouble) : 0.0f;
    }
}

/* d comes zeroed from calloc (see state.h). v1: a 1x1 tile, type ignored. */
static void parse_widget(widget_t *d, const cJSON *w, int v1)
{
    const char *type = v1 ? NULL : get_str(w, "type");
    if (!type)
        type = "tile";
    d->kind = kind_of(type);
    copy_utf8(d->type, sizeof d->type, type);
    copy_utf8(d->id, sizeof d->id, get_str(w, "id"));
    copy_utf8(d->title, sizeof d->title, get_str(w, "title"));
    copy_utf8(d->value, sizeof d->value, get_str(w, "value"));
    copy_utf8(d->unit, sizeof d->unit, get_str(w, "unit"));
    copy_utf8(d->description, sizeof d->description, get_str(w, "description"));
    copy_utf8(d->detail, sizeof d->detail, get_str(w, "detail"));
    copy_utf8(d->updated_at, sizeof d->updated_at, get_str(w, "updatedAt"));
    d->status = parse_status(get_str(w, "status"));
    if (v1) {
        d->w = d->h = 1;
        return;
    }
    d->w = span_of(cJSON_GetObjectItemCaseSensitive(w, "w"));
    d->h = span_of(cJSON_GetObjectItemCaseSensitive(w, "h"));
    d->legend = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(w, "legend"));
    switch (d->kind) {
    case W_LINE:
        parse_series(d, w, 1);
        break;
    case W_BAR:
        parse_series(d, w, 0);
        parse_labels(d, w);
        break;
    case W_DONUT:
        parse_segments(d, w);
        break;
    default:
        break;
    }
}

static int has_id(const cJSON *obj)
{
    const char *id = get_str(obj, "id");
    return cJSON_IsObject(obj) && id && *id;
}

/* Fill p's widgets from arr (may be NULL or not an array: empty page).
 * Returns 0, or -1 when out of memory. */
static int parse_widgets(page_t *p, const cJSON *arr, int v1)
{
    if (!cJSON_IsArray(arr))
        return 0;
    int size = cJSON_GetArraySize(arr);
    if (size > PBM_MAX_WIDGETS)
        size = PBM_MAX_WIDGETS;
    if (size <= 0)
        return 0;
    p->widgets = calloc((size_t)size, sizeof *p->widgets);
    if (!p->widgets)
        return -1;
    const cJSON *w;
    cJSON_ArrayForEach(w, arr) {
        if (!has_id(w))
            continue;
        p->n_widgets_total++;
        if (p->n_widgets >= PBM_MAX_WIDGETS)
            continue; /* counted for the "+N more" footer, not stored */
        parse_widget(&p->widgets[p->n_widgets++], w, v1);
    }
    return 0;
}

static int parse_pages(dash_state *s, const cJSON *pages)
{
    const cJSON *pg;
    cJSON_ArrayForEach(pg, pages) {
        if (!has_id(pg))
            continue;
        s->n_pages_total++;
        if (s->n_pages >= PBM_MAX_PAGES)
            continue;
        page_t *p = &s->pages[s->n_pages++];
        copy_utf8(p->id, sizeof p->id, get_str(pg, "id"));
        copy_utf8(p->title, sizeof p->title, get_str(pg, "title"));
        p->cols = int_of(cJSON_GetObjectItemCaseSensitive(pg, "cols"), 0, 8, 0);
        p->rows = int_of(cJSON_GetObjectItemCaseSensitive(pg, "rows"), 0, 8, 0);
        if (parse_widgets(p, cJSON_GetObjectItemCaseSensitive(pg, "widgets"), 0) < 0)
            return -1;
    }
    return 0;
}

dash_state *state_parse(const char *json, size_t len, char *err, size_t n)
{
    if (err && n)
        err[0] = '\0';
    if (!json) {
        set_err(err, n, "no input");
        return NULL;
    }
    cJSON *root = cJSON_ParseWithLength(json, len);
    if (!root) {
        set_err(err, n, "invalid JSON");
        return NULL;
    }
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        set_err(err, n, "JSON root is not an object");
        return NULL;
    }
    const cJSON *pages = cJSON_GetObjectItemCaseSensitive(root, "pages");
    const cJSON *tiles = cJSON_GetObjectItemCaseSensitive(root, "tiles");
    if (!cJSON_IsArray(pages) && !cJSON_IsArray(tiles)) {
        cJSON_Delete(root);
        set_err(err, n, "missing 'pages' or 'tiles' array");
        return NULL;
    }

    dash_state *s = calloc(1, sizeof *s);
    if (!s) {
        cJSON_Delete(root);
        set_err(err, n, "out of memory");
        return NULL;
    }

    const cJSON *ver = cJSON_GetObjectItemCaseSensitive(root, "version");
    if (cJSON_IsNumber(ver) && ver->valuedouble > -9.0e18 && ver->valuedouble < 9.0e18)
        s->version = (long long)ver->valuedouble;
    else if (cJSON_IsString(ver))
        s->version = strtoll(ver->valuestring, NULL, 10);
    copy_utf8(s->title, sizeof s->title, get_str(root, "title"));
    copy_utf8(s->updated_at, sizeof s->updated_at, get_str(root, "updatedAt"));

    int rc;
    if (cJSON_IsArray(pages)) {
        rc = parse_pages(s, pages);
    } else {
        /* v1: one page "main", auto grid, every tile 1x1 */
        page_t *p = &s->pages[0];
        s->n_pages = s->n_pages_total = 1;
        copy_utf8(p->id, sizeof p->id, "main");
        rc = parse_widgets(p, tiles, 1);
    }
    cJSON_Delete(root);
    if (rc < 0) {
        state_free(s);
        set_err(err, n, "out of memory");
        return NULL;
    }
    for (int i = 0; i < s->n_pages; i++)
        s->n_widgets_all += s->pages[i].n_widgets;
    return s;
}

void state_free(dash_state *s)
{
    if (!s)
        return;
    for (int i = 0; i < PBM_MAX_PAGES; i++)
        free(s->pages[i].widgets);
    free(s);
}

/* Widgets come from calloc and are written field by field (state.h), so
 * padding and unused bytes are 0 and memcmp compares the content. */
int widget_equal(const widget_t *a, const widget_t *b)
{
    return memcmp(a, b, sizeof *a) == 0;
}

int state_find_page(const dash_state *s, const char *id)
{
    if (!s || !id)
        return -1;
    for (int i = 0; i < s->n_pages; i++)
        if (strcmp(s->pages[i].id, id) == 0)
            return i;
    return -1;
}

int page_step(int cur, int n, int dir)
{
    if (n <= 0)
        return 0;
    return ((cur + dir) % n + n) % n;
}

int page_follow(const dash_state *s, const char *id, int cur)
{
    if (!s || s->n_pages <= 0)
        return 0;
    int idx = state_find_page(s, id);
    if (idx >= 0)
        return idx;
    if (cur > s->n_pages - 1)
        cur = s->n_pages - 1;
    return cur < 0 ? 0 : cur;
}
