/* test_state.c: state_parse (v2 pages, v1 tiles), widget_equal,
 * state_find_page, page_step, page_follow. */
#include "../src/state.h"
#include "testutil.h"

#include <stdlib.h>

/* widget i of the v1 page */
#define TL(s, i) (&(s)->pages[0].widgets[i])

static dash_state *parse(const char *json, char *err, size_t n)
{
    return state_parse(json, strlen(json), err, n);
}

/* The v1 example (root `tiles`): one page "main". */
static const char *k_example =
    "{\n"
    "  \"version\": 1796361172,\n"
    "  \"updatedAt\": \"2026-12-04T05:12:51.437Z\",\n"
    "  \"title\": \"Demo dashboard\",\n"
    "  \"tiles\": [\n"
    "    {\"id\": \"cpu\", \"title\": \"CPU\", \"value\": \"37\", \"unit\": \"%\", \"status\": \"ok\", "
    "\"updatedAt\": \"2026-12-04T05:12:51.437Z\"},\n"
    "    {\"id\": \"build\", \"title\": \"Build\", \"value\": \"failed\", \"status\": \"error\", "
    "\"detail\": \"#101 main\", \"updatedAt\": \"2026-12-04T05:12:51.437Z\"}\n"
    "  ]\n"
    "}\n";

static void test_example(void)
{
    char err[128];
    dash_state *s = parse(k_example, err, sizeof err);
    CHECK(s != NULL);
    if (!s)
        return;
    CHECK_INT(s->version, 1796361172LL);
    CHECK_STR(s->title, "Demo dashboard");
    CHECK_STR(s->updated_at, "2026-12-04T05:12:51.437Z");
    CHECK_INT(s->n_pages, 1);
    CHECK_INT(s->n_pages_total, 1);
    CHECK_INT(s->n_widgets_all, 2);
    CHECK_STR(s->pages[0].id, "main");
    CHECK_STR(s->pages[0].title, "");
    CHECK_INT(s->pages[0].cols, 0);
    CHECK_INT(s->pages[0].rows, 0);
    CHECK_INT(s->pages[0].n_widgets, 2);
    CHECK_INT(s->pages[0].n_widgets_total, 2);
    widget_t *t = TL(s, 0);
    CHECK_INT(t->kind, W_TILE);
    CHECK_STR(t->type, "tile");
    CHECK_INT(t->w, 1);
    CHECK_INT(t->h, 1);
    CHECK_STR(t->id, "cpu");
    CHECK_STR(t->title, "CPU");
    CHECK_STR(t->value, "37");
    CHECK_STR(t->unit, "%");
    CHECK_STR(t->detail, "");
    CHECK_INT(t->status, ST_OK);
    CHECK_STR(t->updated_at, "2026-12-04T05:12:51.437Z");
    t = TL(s, 1);
    CHECK_INT(t->kind, W_TILE);
    CHECK_INT(t->w, 1);
    CHECK_INT(t->h, 1);
    CHECK_STR(t->id, "build");
    CHECK_STR(t->value, "failed");
    CHECK_STR(t->unit, "");
    CHECK_STR(t->detail, "#101 main");
    CHECK_INT(t->status, ST_ERROR);

    /* widget_equal */
    dash_state *s2 = parse(k_example, NULL, 0);
    CHECK(s2 != NULL);
    if (s2) {
        CHECK(widget_equal(TL(s, 0), TL(s2, 0)));
        CHECK(widget_equal(TL(s, 1), TL(s2, 1)));
        CHECK(!widget_equal(TL(s, 0), TL(s2, 1)));
        TL(s2, 0)->status = ST_WARN;
        CHECK(!widget_equal(TL(s, 0), TL(s2, 0)));
        TL(s2, 0)->status = ST_OK;
        strcpy(TL(s2, 0)->unit, "%%");
        CHECK(!widget_equal(TL(s, 0), TL(s2, 0)));
        state_free(s2);
    }
    state_free(s);
    state_free(NULL);

    /* length is honoured: parse only a prefix -> invalid */
    s = state_parse(k_example, 40, err, sizeof err);
    CHECK(s == NULL);
}

static void test_fields(void)
{
    char err[128];
    dash_state *s = parse(
        "{\"version\":1.796361173e9,\"future\":{\"x\":[1,2]},\"tiles\":["
        "{\"id\":\"a\",\"title\":\"A\",\"value\":\"1\",\"status\":\"warn\",\"extra\":true},"
        "{\"title\":\"no id\",\"value\":\"x\",\"status\":\"ok\"},"
        "{\"id\":\"\",\"value\":\"empty id\"},"
        "{\"id\":5,\"value\":\"numeric id\"},"
        "\"not an object\","
        "{\"id\":\"b\",\"status\":\"purple\"},"
        "{\"id\":\"c\",\"status\":\"unknown\",\"unit\":null,\"detail\":42},"
        "{\"id\":\"d\"}"
        "]}",
        err, sizeof err);
    CHECK(s != NULL);
    if (!s)
        return;
    CHECK_INT(s->version, 1796361173LL);
    CHECK_STR(s->title, "");
    CHECK_STR(s->updated_at, "");
    CHECK_INT(s->pages[0].n_widgets, 4);
    CHECK_STR(TL(s, 0)->id, "a");
    CHECK_INT(TL(s, 0)->status, ST_WARN);
    CHECK_STR(TL(s, 0)->unit, "");
    CHECK_STR(TL(s, 0)->detail, "");
    CHECK_STR(TL(s, 1)->id, "b");
    CHECK_INT(TL(s, 1)->status, ST_UNKNOWN);
    CHECK_STR(TL(s, 1)->title, "");
    CHECK_STR(TL(s, 1)->value, "");
    CHECK_STR(TL(s, 2)->id, "c");
    CHECK_INT(TL(s, 2)->status, ST_UNKNOWN);
    CHECK_STR(TL(s, 2)->unit, "");
    CHECK_STR(TL(s, 2)->detail, "");
    CHECK_STR(TL(s, 3)->id, "d");
    CHECK_INT(TL(s, 3)->status, ST_UNKNOWN);
    state_free(s);

    /* empty tile list is valid */
    s = parse("{\"version\":3,\"title\":\"t\",\"tiles\":[]}", err, sizeof err);
    CHECK(s != NULL);
    if (s) {
        CHECK_INT(s->pages[0].n_widgets, 0);
        CHECK_INT(s->version, 3);
        state_free(s);
    }
}

static void test_utf8(void)
{
    char err[128];
    /* the server sends only ASCII: \u00e9 must become UTF-8 C3 A9 */
    dash_state *s = parse("{\"version\":1,\"title\":\"Caf\\u00e9\",\"tiles\":["
                          "{\"id\":\"t\",\"title\":\"\\u00c9t\\u00e9\",\"value\":\"\\u20ac5\","
                          "\"unit\":\"\\u00b0C\",\"status\":\"ok\","
                          "\"detail\":\"\\ud83d\\ude00\"}]}",
                          err, sizeof err);
    CHECK(s != NULL);
    if (!s)
        return;
    CHECK_STR(s->title, "Caf\xC3\xA9");
    CHECK_STR(TL(s, 0)->title, "\xC3\x89t\xC3\xA9");
    CHECK_STR(TL(s, 0)->value, "\xE2\x82\xAC" "5");
    CHECK_STR(TL(s, 0)->unit, "\xC2\xB0" "C");
    CHECK_STR(TL(s, 0)->detail, "\xF0\x9F\x98\x80");
    state_free(s);
}

static void test_truncation(void)
{
    char err[128];
    char json[4096], unit[64], title[300], detail[600];

    /* unit[32]: 30 ASCII + "é" (2 bytes) = 32 bytes -> é does not fit */
    memset(unit, 'u', 30);
    strcpy(unit + 30, "\\u00e9");
    /* title[128]: 126 ASCII + "€" (3 bytes) -> € dropped, 126 bytes kept */
    memset(title, 't', 126);
    strcpy(title + 126, "\\u20ac");
    /* detail[256]: 85 x "€" = 255 bytes fits exactly; 86 x "€" does not */
    detail[0] = '\0';
    for (int i = 0; i < 86; i++)
        strcat(detail, "\\u20ac");
    snprintf(json, sizeof json,
             "{\"version\":1,\"tiles\":[{\"id\":\"x\",\"title\":\"%s\",\"unit\":\"%s\","
             "\"detail\":\"%s\",\"value\":\"ok\"}]}",
             title, unit, detail);
    dash_state *s = parse(json, err, sizeof err);
    CHECK(s != NULL);
    if (!s)
        return;
    widget_t *t = TL(s, 0);
    CHECK_INT(strlen(t->unit), 30);
    CHECK(t->unit[29] == 'u');
    CHECK_INT(strlen(t->title), 126);
    CHECK_INT(strlen(t->detail), 255);
    CHECK(memcmp(t->detail + 252, "\xE2\x82\xAC", 3) == 0);
    state_free(s);

    /* 29 ASCII + é = 31 bytes: fits in unit[32] */
    memset(unit, 'u', 29);
    strcpy(unit + 29, "\\u00e9");
    snprintf(json, sizeof json, "{\"tiles\":[{\"id\":\"x\",\"unit\":\"%s\"}]}", unit);
    s = parse(json, err, sizeof err);
    CHECK(s != NULL);
    if (s) {
        CHECK_INT(strlen(TL(s, 0)->unit), 31);
        CHECK(memcmp(TL(s, 0)->unit + 29, "\xC3\xA9", 2) == 0);
        state_free(s);
    }

    /* id: 64 chars fit, 65 are cut to 64 */
    char id[80];
    memset(id, 'i', 65);
    id[65] = '\0';
    snprintf(json, sizeof json, "{\"tiles\":[{\"id\":\"%s\"}]}", id);
    s = parse(json, err, sizeof err);
    CHECK(s != NULL);
    if (s) {
        CHECK_INT(strlen(TL(s, 0)->id), 64);
        state_free(s);
    }
}

static void test_cap(void)
{
    char json[8192] = "{\"version\":9,\"tiles\":[";
    for (int i = 0; i < 40; i++) {
        char one[64];
        snprintf(one, sizeof one, "%s{\"id\":\"t%d\",\"value\":\"%d\"}", i ? "," : "", i, i);
        strcat(json, one);
    }
    strcat(json, "]}");
    char err[128];
    dash_state *s = parse(json, err, sizeof err);
    CHECK(s != NULL);
    if (!s)
        return;
    CHECK_INT(s->pages[0].n_widgets, PBM_MAX_WIDGETS);
    CHECK_INT(s->pages[0].n_widgets_total, 40);
    CHECK_STR(TL(s, 0)->id, "t0");
    CHECK_STR(TL(s, 31)->id, "t31");
    state_free(s);
}

static void test_errors(void)
{
    static const char *const bad[] = {
        "",
        "garbage",
        "{\"version\":1,\"tiles\":[",
        "{\"version\":1,\"tiles\":[{\"id\":\"a\"}]",
        "[1,2,3]",
        "\"tiles\"",
        "{\"version\":1}",
        "{\"version\":1,\"tiles\":{}}",
        "{\"version\":1,\"pages\":{},\"tiles\":null}",
        "{\"version\":1,\"pages\":\"[]\"}",
        "{\"version\":1,\"tiles\":null}",
        "{\"version\":1,\"tiles\":\"[]\"}",
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        char err[128] = "";
        dash_state *s = parse(bad[i], err, sizeof err);
        CHECK(s == NULL);
        CHECK(err[0] != '\0');
        state_free(s);
    }
    CHECK(state_parse(NULL, 0, NULL, 0) == NULL);
    /* (m) neither pages nor tiles */
    char err[128];
    CHECK(parse("{\"version\":1,\"title\":\"x\"}", err, sizeof err) == NULL);
    CHECK_STR(err, "missing 'pages' or 'tiles' array");
    /* small err buffer */
    char tiny[4];
    CHECK(parse("nope", tiny, sizeof tiny) == NULL);
    CHECK(strlen(tiny) == 3);
}

/* ---- v2 (pages) ---------------------------------------------------------- */

/* A v2 document in the shape of docs/protocol.md: tile, line, bar, donut. */
static const char *k_v2 =
    "{\"version\":42,\"updatedAt\":\"2026-12-04T05:12:51.437Z\",\"title\":\"Demo\",\n"
    " \"pages\":[\n"
    "  {\"id\":\"overview\",\"title\":\"Overview\",\"cols\":2,\"widgets\":[\n"
    "   {\"type\":\"tile\",\"id\":\"cpu\",\"title\":\"CPU\",\"value\":\"37\",\"unit\":\"%\",\n"
    "    \"description\":\"all cores\",\"status\":\"ok\",\"updatedAt\":\"2026-12-04T05:12:51.437Z\"}\n"
    "  ]},\n"
    "  {\"id\":\"trends\",\"title\":\"Trends\",\"cols\":2,\"rows\":3,\"widgets\":[\n"
    "   {\"type\":\"line\",\"id\":\"cpu_hist\",\"title\":\"CPU history\",\"w\":2,\"h\":1,\n"
    "    \"value\":\"37\",\"unit\":\"%\",\"description\":\"last 60 samples\",\n"
    "    \"series\":[{\"label\":\"CPU\",\"values\":[10,20.5,37]},\n"
    "              {\"label\":\"RAM\",\"values\":[50,51,52],\"shade\":10}],\n"
    "    \"min\":0,\"max\":100,\"legend\":true,\"status\":\"warn\",\"detail\":\"peak 90\",\n"
    "    \"updatedAt\":\"2026-12-04T05:12:51.437Z\"},\n"
    "   {\"type\":\"donut\",\"id\":\"disk_use\",\"title\":\"Disk\",\"value\":\"52\",\"unit\":\"%\",\n"
    "    \"segments\":[{\"label\":\"used 52%\",\"value\":52},{\"label\":\"free\",\"value\":48,\"shade\":13}],\n"
    "    \"legend\":true,\"status\":\"ok\",\"updatedAt\":\"2026-12-04T05:12:51.437Z\"},\n"
    "   {\"type\":\"bar\",\"id\":\"requests\",\"title\":\"Requests\",\"description\":\"per demo tick\",\n"
    "    \"labels\":[\"-2\",\"-1\",\"now\"],\n"
    "    \"series\":[{\"label\":\"ok\",\"values\":[80,120,150],\"shade\":10},\n"
    "              {\"label\":\"errors\",\"values\":[1,7,0],\"shade\":0}],\n"
    "    \"min\":0,\"legend\":true,\"status\":\"error\",\"updatedAt\":\"2026-12-04T05:12:51.437Z\"}\n"
    "  ]}\n"
    " ]}\n";

static void test_v2_example(void)
{
    char err[128];
    dash_state *s = parse(k_v2, err, sizeof err);
    CHECK(s != NULL);
    if (!s)
        return;
    CHECK_INT(s->version, 42);
    CHECK_STR(s->title, "Demo");
    CHECK_INT(s->n_pages, 2);
    CHECK_INT(s->n_pages_total, 2);
    CHECK_INT(s->n_widgets_all, 4);

    page_t *p = &s->pages[0];
    CHECK_STR(p->id, "overview");
    CHECK_STR(p->title, "Overview");
    CHECK_INT(p->cols, 2);
    CHECK_INT(p->rows, 0);
    CHECK_INT(p->n_widgets, 1);
    widget_t *w = &p->widgets[0];
    CHECK_INT(w->kind, W_TILE);
    CHECK_STR(w->type, "tile");
    CHECK_STR(w->value, "37");
    CHECK_STR(w->unit, "%");
    CHECK_STR(w->description, "all cores");
    CHECK_INT(w->w, 1);
    CHECK_INT(w->h, 1);
    CHECK_INT(w->legend, 0);
    CHECK_INT(w->n_series, 0);

    p = &s->pages[1];
    CHECK_STR(p->id, "trends");
    CHECK_INT(p->cols, 2);
    CHECK_INT(p->rows, 3);
    CHECK_INT(p->n_widgets, 3);
    CHECK_INT(p->n_widgets_total, 3);

    w = &p->widgets[0];
    CHECK_INT(w->kind, W_LINE);
    CHECK_STR(w->type, "line");
    CHECK_STR(w->id, "cpu_hist");
    CHECK_STR(w->title, "CPU history");
    CHECK_INT(w->w, 2);
    CHECK_INT(w->h, 1);
    CHECK_STR(w->value, "37");
    CHECK_STR(w->unit, "%");
    CHECK_STR(w->description, "last 60 samples");
    CHECK_STR(w->detail, "peak 90");
    CHECK_INT(w->status, ST_WARN);
    CHECK_INT(w->legend, 1);
    CHECK_INT(w->has_min, 1);
    CHECK_INT(w->has_max, 1);
    CHECK(w->min == 0.0f && w->max == 100.0f);
    CHECK_INT(w->n_series, 2);
    CHECK_STR(w->series[0].label, "CPU");
    CHECK_INT(w->series[0].shade, -1);
    CHECK_INT(w->series[0].n, 3);
    CHECK(w->series[0].v[0] == 10.0f && w->series[0].v[1] == 20.5f && w->series[0].v[2] == 37.0f);
    CHECK_STR(w->series[1].label, "RAM");
    CHECK_INT(w->series[1].shade, 10);
    CHECK(w->series[1].v[2] == 52.0f);
    CHECK_INT(w->n_labels, 0);
    CHECK_INT(w->n_segments, 0);

    w = &p->widgets[1];
    CHECK_INT(w->kind, W_DONUT);
    CHECK_STR(w->value, "52");
    CHECK_INT(w->legend, 1);
    CHECK_INT(w->n_segments, 2);
    CHECK_STR(w->segments[0].label, "used 52%");
    CHECK(w->segments[0].value == 52.0f);
    CHECK_INT(w->segments[0].shade, -1);
    CHECK_STR(w->segments[1].label, "free");
    CHECK(w->segments[1].value == 48.0f);
    CHECK_INT(w->segments[1].shade, 13);
    CHECK_INT(w->n_series, 0);

    w = &p->widgets[2];
    CHECK_INT(w->kind, W_BAR);
    CHECK_STR(w->description, "per demo tick");
    CHECK_INT(w->status, ST_ERROR);
    CHECK_INT(w->n_labels, 3);
    CHECK_STR(w->labels[0], "-2");
    CHECK_STR(w->labels[2], "now");
    CHECK_INT(w->n_series, 2);
    CHECK_STR(w->series[1].label, "errors");
    CHECK_INT(w->series[1].shade, 0);
    CHECK_INT(w->series[1].n, 3);
    CHECK(w->series[1].v[1] == 7.0f);
    CHECK_INT(w->has_min, 1);
    CHECK_INT(w->has_max, 0);
    CHECK_INT(w->legend, 1);
    state_free(s);
}

/* (b) type; (c) pages beat tiles */
static void test_types(void)
{
    char err[128];
    dash_state *s = parse(
        "{\"pages\":[{\"id\":\"p\",\"widgets\":["
        "{\"id\":\"a\",\"type\":\"gauge\",\"title\":\"G\",\"series\":[{\"values\":[1]}]},"
        "{\"id\":\"b\"},"
        "{\"id\":\"c\",\"type\":5},"
        "{\"id\":\"d\",\"type\":\"a-very-long-type-name-that-is-cut\"},"
        "{\"id\":\"e\",\"type\":\"LINE\"}]}],"
        "\"tiles\":[{\"id\":\"t1\"},{\"id\":\"t2\"}]}",
        err, sizeof err);
    CHECK(s != NULL);
    if (!s)
        return;
    CHECK_INT(s->n_pages, 1);
    CHECK_STR(s->pages[0].id, "p");
    page_t *p = &s->pages[0];
    CHECK_INT(p->n_widgets, 5);
    CHECK_INT(p->widgets[0].kind, W_OTHER);
    CHECK_STR(p->widgets[0].type, "gauge");
    CHECK_STR(p->widgets[0].title, "G");
    CHECK_INT(p->widgets[0].n_series, 0);
    CHECK_INT(p->widgets[1].kind, W_TILE);
    CHECK_STR(p->widgets[1].type, "tile");
    CHECK_INT(p->widgets[2].kind, W_TILE);   /* not a string: missing */
    CHECK_INT(p->widgets[3].kind, W_OTHER);
    CHECK_INT(strlen(p->widgets[3].type), 23);
    CHECK_INT(p->widgets[4].kind, W_OTHER);  /* case sensitive */
    state_free(s);

    /* v1: a type on a tile is ignored */
    s = parse("{\"tiles\":[{\"id\":\"a\",\"type\":\"line\",\"w\":2,"
              "\"series\":[{\"values\":[1]}]}]}", err, sizeof err);
    CHECK(s != NULL);
    if (s) {
        CHECK_INT(TL(s, 0)->kind, W_TILE);
        CHECK_INT(TL(s, 0)->w, 1);
        CHECK_INT(TL(s, 0)->n_series, 0);
        state_free(s);
    }
}

/* (d) pages without id, 9th page; empty/missing widgets */
static void test_pages(void)
{
    char json[4096] = "{\"pages\":[{\"title\":\"no id\",\"widgets\":[{\"id\":\"x\"}]},"
                      "{\"id\":\"\"},\"str\",";
    for (int i = 0; i < 9; i++) {
        char one[96];
        snprintf(one, sizeof one, "%s{\"id\":\"p%d\",\"title\":\"P%d\"%s}", i ? "," : "", i, i,
                 i == 0 ? ",\"widgets\":[{\"id\":\"w\"}]" : i == 1 ? ",\"widgets\":[]" : "");
        strcat(json, one);
    }
    strcat(json, "]}");
    char err[128];
    dash_state *s = parse(json, err, sizeof err);
    CHECK(s != NULL);
    if (!s)
        return;
    CHECK_INT(s->n_pages, PBM_MAX_PAGES);
    CHECK_INT(s->n_pages_total, 9);
    CHECK_STR(s->pages[0].id, "p0");
    CHECK_STR(s->pages[7].id, "p7");
    CHECK_STR(s->pages[7].title, "P7");
    CHECK_INT(s->pages[0].n_widgets, 1);
    CHECK_INT(s->pages[1].n_widgets, 0);
    CHECK_INT(s->pages[2].n_widgets, 0);
    CHECK(s->pages[2].widgets == NULL);
    CHECK_INT(s->n_widgets_all, 1);
    state_free(s);

    /* empty pages array is valid */
    s = parse("{\"version\":1,\"pages\":[]}", err, sizeof err);
    CHECK(s != NULL);
    if (s) {
        CHECK_INT(s->n_pages, 0);
        state_free(s);
    }
}

/* (e) 40 widgets on a page */
static void test_widget_cap(void)
{
    char json[8192] = "{\"pages\":[{\"id\":\"p\",\"widgets\":[{\"title\":\"no id\"},";
    for (int i = 0; i < 40; i++) {
        char one[64];
        snprintf(one, sizeof one, "%s{\"id\":\"w%d\"}", i ? "," : "", i);
        strcat(json, one);
    }
    strcat(json, "]}]}");
    char err[128];
    dash_state *s = parse(json, err, sizeof err);
    CHECK(s != NULL);
    if (!s)
        return;
    CHECK_INT(s->pages[0].n_widgets, PBM_MAX_WIDGETS);
    CHECK_INT(s->pages[0].n_widgets_total, 40);
    CHECK_STR(s->pages[0].widgets[31].id, "w31");
    CHECK_INT(s->n_widgets_all, 32);
    state_free(s);
}

/* (f) line series */
static void test_line(void)
{
    char json[8192] = "{\"pages\":[{\"id\":\"p\",\"widgets\":["
                      "{\"id\":\"a\",\"type\":\"line\",\"min\":-5,\"max\":5.5,\"series\":["
                      "{\"values\":[1,\"x\",2,null,3]},"
                      "{\"label\":\"long\",\"shade\":20,\"values\":[";
    for (int i = 1; i <= 130; i++) {
        char one[16];
        snprintf(one, sizeof one, "%s%d", i > 1 ? "," : "", i);
        strcat(json, one);
    }
    strcat(json, "]},"
                 "{\"shade\":\"x\",\"values\":[]},"
                 "{\"label\":\"4th\",\"values\":[9]}]},"
                 "{\"id\":\"b\",\"type\":\"line\",\"series\":[\"no\",{\"shade\":-3,\"values\":7}],"
                 "\"min\":\"0\"}]}]}");
    char err[128];
    dash_state *s = parse(json, err, sizeof err);
    CHECK(s != NULL);
    if (!s)
        return;
    widget_t *w = &s->pages[0].widgets[0];
    CHECK_INT(w->n_series, 3);
    CHECK_INT(w->series[0].n, 3);
    CHECK(w->series[0].v[0] == 1.0f && w->series[0].v[1] == 2.0f && w->series[0].v[2] == 3.0f);
    CHECK_STR(w->series[0].label, "");
    CHECK_INT(w->series[0].shade, -1);
    CHECK_INT(w->series[1].n, PBM_MAX_POINTS);
    CHECK(w->series[1].v[0] == 11.0f);
    CHECK(w->series[1].v[119] == 130.0f);
    CHECK_INT(w->series[1].shade, 15);
    CHECK_INT(w->series[2].shade, -1);
    CHECK_INT(w->series[2].n, 0);
    CHECK_INT(w->has_min, 1);
    CHECK_INT(w->has_max, 1);
    CHECK(w->min == -5.0f && w->max == 5.5f);

    w = &s->pages[0].widgets[1];
    CHECK_INT(w->n_series, 1);           /* "no" is not an object */
    CHECK_INT(w->series[0].shade, 0);    /* -3 cut to 0 */
    CHECK_INT(w->series[0].n, 0);        /* values not an array */
    CHECK_INT(w->has_min, 0);            /* "0" is not a number */
    CHECK_INT(w->has_max, 0);
    CHECK(w->min == 0.0f && w->max == 0.0f);
    state_free(s);
}

/* (g) bar values and labels */
static void test_bar(void)
{
    char json[4096] = "{\"pages\":[{\"id\":\"p\",\"widgets\":["
                      "{\"id\":\"a\",\"type\":\"bar\",\"labels\":[\"a\",5,\"c\"],\"series\":["
                      "{\"values\":[";
    for (int i = 1; i <= 30; i++) {
        char one[16];
        snprintf(one, sizeof one, "%s%d", i > 1 ? "," : "", i);
        strcat(json, one);
    }
    strcat(json, "]}]},{\"id\":\"b\",\"type\":\"bar\",\"labels\":[");
    for (int i = 0; i < 30; i++)
        strcat(json, i ? ",\"l\"" : "\"l\"");
    strcat(json, "]}]}]}");
    char err[128];
    dash_state *s = parse(json, err, sizeof err);
    CHECK(s != NULL);
    if (!s)
        return;
    widget_t *w = &s->pages[0].widgets[0];
    CHECK_INT(w->n_series, 1);
    CHECK_INT(w->series[0].n, PBM_MAX_BARS);
    CHECK(w->series[0].v[0] == 1.0f && w->series[0].v[23] == 24.0f);
    CHECK_INT(w->n_labels, 3);
    CHECK_STR(w->labels[0], "a");
    CHECK_STR(w->labels[1], "");
    CHECK_STR(w->labels[2], "c");
    CHECK_INT(s->pages[0].widgets[1].n_labels, PBM_MAX_BARS);
    state_free(s);
}

/* (h) donut segments */
static void test_donut(void)
{
    char err[128];
    dash_state *s = parse(
        "{\"pages\":[{\"id\":\"p\",\"widgets\":[{\"id\":\"d\",\"type\":\"donut\",\"segments\":["
        "{\"label\":\"a\",\"value\":-5},{\"label\":\"b\",\"value\":\"3\"},1,"
        "{\"label\":\"c\",\"value\":2.5,\"shade\":3},{\"value\":1},{\"value\":1},{\"value\":1},"
        "{\"label\":\"7th\",\"value\":1}]}]}]}",
        err, sizeof err);
    CHECK(s != NULL);
    if (!s)
        return;
    widget_t *w = &s->pages[0].widgets[0];
    CHECK_INT(w->n_segments, PBM_MAX_SEGMENTS);
    CHECK(w->segments[0].value == 0.0f);
    CHECK(w->segments[1].value == 0.0f);
    CHECK_STR(w->segments[2].label, "c");
    CHECK(w->segments[2].value == 2.5f);
    CHECK_INT(w->segments[2].shade, 3);
    CHECK_INT(w->segments[3].shade, -1);
    CHECK_STR(w->segments[5].label, "");
    state_free(s);
}

/* (i) spans and page grid */
static void test_spans(void)
{
    char err[128];
    dash_state *s = parse(
        "{\"pages\":[{\"id\":\"p\",\"rows\":99,\"widgets\":["
        "{\"id\":\"a\"},{\"id\":\"b\",\"w\":0,\"h\":-4},{\"id\":\"c\",\"w\":2.7,\"h\":3},"
        "{\"id\":\"d\",\"w\":99,\"h\":1e300},{\"id\":\"e\",\"w\":\"2\",\"h\":true}]},"
        "{\"id\":\"q\",\"cols\":-3,\"rows\":2.9},{\"id\":\"r\",\"cols\":\"2\",\"rows\":null}]}",
        err, sizeof err);
    CHECK(s != NULL);
    if (!s)
        return;
    widget_t *w = s->pages[0].widgets;
    CHECK_INT(w[0].w, 1);
    CHECK_INT(w[0].h, 1);
    CHECK_INT(w[1].w, 1);
    CHECK_INT(w[1].h, 1);
    CHECK_INT(w[2].w, 2);
    CHECK_INT(w[2].h, 3);
    CHECK_INT(w[3].w, PBM_MAX_SPAN);
    CHECK_INT(w[3].h, PBM_MAX_SPAN);
    CHECK_INT(w[4].w, 1);
    CHECK_INT(w[4].h, 1);
    CHECK_INT(s->pages[0].cols, 0);
    CHECK_INT(s->pages[0].rows, 8);
    CHECK_INT(s->pages[1].cols, 0);
    CHECK_INT(s->pages[1].rows, 2);
    CHECK_INT(s->pages[2].cols, 0);
    CHECK_INT(s->pages[2].rows, 0);
    state_free(s);
}

/* (j) widget_equal sees every kind of change */
static void test_equal(void)
{
    dash_state *a = parse(k_v2, NULL, 0), *b = parse(k_v2, NULL, 0);
    CHECK(a != NULL && b != NULL);
    if (!a || !b) {
        state_free(a);
        state_free(b);
        return;
    }
    for (int p = 0; p < a->n_pages; p++)
        for (int i = 0; i < a->pages[p].n_widgets; i++)
            CHECK(widget_equal(&a->pages[p].widgets[i], &b->pages[p].widgets[i]));

    widget_t *x = &a->pages[1].widgets[0], *y = &b->pages[1].widgets[0];
    widget_t keep;
    memcpy(&keep, y, sizeof keep);
#define MUT(stmt)                              \
    do {                                       \
        stmt;                                  \
        CHECK(!widget_equal(x, y));            \
        memcpy(y, &keep, sizeof keep);         \
        CHECK(widget_equal(x, y));             \
    } while (0)
    MUT(y->series[0].v[1] = 21.0f);
    MUT(y->min = 1.0f);
    MUT(y->series[1].shade = 11);
    MUT(y->legend = 0);
    MUT(y->w = 1);
    MUT(strcpy(y->description, "last 61 samples"));
#undef MUT
    state_free(a);
    state_free(b);

    /* a changed point in the document gives unequal widgets */
    const char *d1 = "{\"pages\":[{\"id\":\"p\",\"widgets\":[{\"id\":\"l\",\"type\":\"line\","
                     "\"series\":[{\"values\":[1,2,3]}]}]}]}";
    const char *d2 = "{\"pages\":[{\"id\":\"p\",\"widgets\":[{\"id\":\"l\",\"type\":\"line\","
                     "\"series\":[{\"values\":[1,2,4]}]}]}]}";
    a = parse(d1, NULL, 0);
    b = parse(d2, NULL, 0);
    CHECK(a && b);
    if (a && b)
        CHECK(!widget_equal(&a->pages[0].widgets[0], &b->pages[0].widgets[0]));
    state_free(a);
    state_free(b);
}

/* (k) state_find_page, (l) page_step */
static void test_pages_helpers(void)
{
    dash_state *s = parse(k_v2, NULL, 0);
    CHECK(s != NULL);
    CHECK_INT(state_find_page(s, "overview"), 0);
    CHECK_INT(state_find_page(s, "trends"), 1);
    CHECK_INT(state_find_page(s, "nope"), -1);
    CHECK_INT(state_find_page(s, NULL), -1);
    CHECK_INT(state_find_page(NULL, "trends"), -1);
    state_free(s);

    CHECK_INT(page_step(0, 3, -1), 2);
    CHECK_INT(page_step(2, 3, 1), 0);
    CHECK_INT(page_step(1, 3, 1), 2);
    CHECK_INT(page_step(0, 1, 1), 0);
    CHECK_INT(page_step(0, 1, -1), 0);
    CHECK_INT(page_step(0, 0, 1), 0);
    CHECK_INT(page_step(5, -1, -1), 0);
}

/* page_follow: the page is kept by id across updates */
static void test_page_follow(void)
{
    dash_state *s = parse("{\"version\":1,\"pages\":[{\"id\":\"a\",\"widgets\":[]},"
                          "{\"id\":\"b\",\"widgets\":[]},{\"id\":\"c\",\"widgets\":[]}]}",
                          NULL, 0);
    dash_state *r = parse("{\"version\":2,\"pages\":[{\"id\":\"c\",\"widgets\":[]},"
                          "{\"id\":\"a\",\"widgets\":[]}]}", NULL, 0);
    dash_state *z = parse("{\"version\":3,\"pages\":[]}", NULL, 0);
    CHECK(s != NULL && r != NULL && z != NULL);
    if (s && r && z) {
        CHECK_INT(s->n_pages, 3);
        CHECK_INT(z->n_pages, 0);
        CHECK_INT(page_follow(s, "b", 0), 1);     /* kept */
        CHECK_INT(page_follow(r, "c", 2), 0);     /* kept after reordering */
        CHECK_INT(page_follow(r, "a", 0), 1);
        CHECK_INT(page_follow(r, "b", 1), 1);     /* gone: cur stays in range */
        CHECK_INT(page_follow(r, "b", 2), 1);     /* gone: clamped to n-1 */
        CHECK_INT(page_follow(r, "b", -3), 0);    /* clamped to 0 */
        CHECK_INT(page_follow(r, "", 5), 1);      /* empty id: clamped */
        CHECK_INT(page_follow(r, NULL, 1), 1);
        CHECK_INT(page_follow(z, "a", 2), 0);     /* 0 pages */
    }
    CHECK_INT(page_follow(NULL, "a", 3), 0);      /* NULL state */
    state_free(s);
    state_free(r);
    state_free(z);
}

int main(void)
{
    test_example();
    test_fields();
    test_utf8();
    test_truncation();
    test_cap();
    test_errors();
    test_v2_example();
    test_types();
    test_pages();
    test_widget_cap();
    test_line();
    test_bar();
    test_donut();
    test_spans();
    test_equal();
    test_pages_helpers();
    test_page_follow();
    return TEST_DONE("test_state");
}
