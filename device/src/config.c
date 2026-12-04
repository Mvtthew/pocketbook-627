/* config.c: pbmonitor.cfg reader. See config.h. */
#include "config.h"
#include "log.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* Keep identical to pbmonitor.cfg.sample (test_config checks this). */
const char config_sample_text[] =
    "# pbmonitor configuration\n"
    "# Copy to <USB drive>/pbmonitor/pbmonitor.cfg and edit.\n"
    "# Format: key = value, one per line. Lines starting with # are comments.\n"
    "\n"
    "# Base URL of the dashboard server (no path; a trailing / is removed).\n"
    "server_url = http://192.168.1.10:8080\n"
    "\n"
    "# Default seconds between requests, for pages whose server sends no\n"
    "# refreshSec (5-86400).\n"
    "poll_interval_sec = 300\n"
    "\n"
    "# Shortest refresh the app accepts from a page's refreshSec (5-3600).\n"
    "refresh_min_sec = 30\n"
    "\n"
    "# Full e-ink refresh after this many partial updates (1-1000).\n"
    "full_refresh_every = 20\n"
    "\n"
    "# Log detail in pbmonitor.log: error, warn, info or debug.\n"
    "log_level = info\n"
    "\n"
    "# Deep idle (1 = on): on pages whose refresh period is at least\n"
    "# deep_idle_min_sec, turn Wi-Fi off and let the device suspend between\n"
    "# updates; a timer wakes it shortly before the next one, or press a key.\n"
    "deep_idle = 0\n"
    "\n"
    "# Shortest page period (seconds) that uses deep idle (60-86400).\n"
    "deep_idle_min_sec = 300\n";

void config_defaults(pbm_config *c)
{
    memset(c, 0, sizeof *c);
    snprintf(c->server_url, sizeof c->server_url, "%s", "http://192.168.1.10:8080");
    c->poll_interval_sec = 300;
    c->refresh_min_sec = 30;
    c->full_refresh_every = 20;
    c->log_level = PBM_LOG_INFO;
    c->deep_idle = 0;
    c->deep_idle_min_sec = 300;
}

int config_write_sample(const char *path)
{
    FILE *f = fopen(path, "w");
    if (!f)
        return -1;
    size_t len = strlen(config_sample_text);
    int ok = fwrite(config_sample_text, 1, len, f) == len;
    if (fclose(f) != 0)
        ok = 0;
    return ok ? 0 : -1;
}

static char *trim(char *s)
{
    while (*s && isspace((unsigned char)*s))
        s++;
    size_t n = strlen(s);
    while (n > 0 && isspace((unsigned char)s[n - 1]))
        s[--n] = '\0';
    return s;
}

/* Append "line N: what" to err, separated by "; ". */
static void add_err(char *err, size_t n, int lineno, const char *what)
{
    if (!err || n == 0)
        return;
    size_t used = strlen(err);
    if (used + 1 >= n)
        return;
    snprintf(err + used, n - used, "%sline %d: %s", used ? "; " : "", lineno, what);
}

/* Parse a decimal int into *out, clamped to [lo, hi]. Returns 0 ok,
 * 1 ok but clamped, -1 not a number. */
static int parse_int(const char *v, int lo, int hi, int *out)
{
    if (!*v)
        return -1;
    errno = 0;
    char *end;
    long x = strtol(v, &end, 10);
    if (*end != '\0')
        return -1;
    int clamped = errno == ERANGE;
    if (x < lo) { x = lo; clamped = 1; }
    if (x > hi) { x = hi; clamped = 1; }
    *out = (int)x;
    return clamped;
}

static int set_int(const char *key, const char *v, int lo, int hi, int *field,
                   int lineno, char *err, size_t n)
{
    int x;
    int r = parse_int(v, lo, hi, &x);
    if (r < 0) {
        char msg[128];
        snprintf(msg, sizeof msg, "%s: not a number", key);
        add_err(err, n, lineno, msg);
        return -1;
    }
    if (r > 0)
        LOGW("config line %d: %s = %s out of range %d-%d, using %d", lineno, key, v, lo, hi, x);
    *field = x;
    return 0;
}

static int apply(pbm_config *c, const char *key, const char *v, int lineno, char *err, size_t n)
{
    if (strcmp(key, "server_url") == 0) {
        size_t len = strlen(v);
        while (len > 0 && v[len - 1] == '/')
            len--;
        if (len == 0) {
            add_err(err, n, lineno, "server_url: empty");
            return -1;
        }
        if (len >= sizeof c->server_url) {
            add_err(err, n, lineno, "server_url: too long");
            return -1;
        }
        memcpy(c->server_url, v, len);
        c->server_url[len] = '\0';
        return 0;
    }
    if (strcmp(key, "mode") == 0 || strcmp(key, "sse_timeout_sec") == 0) {
        LOGW("config line %d: '%s' is no longer used (the app only polls), ignored", lineno, key);
        return 0;
    }
    if (strcmp(key, "poll_interval_sec") == 0)
        return set_int(key, v, 5, 86400, &c->poll_interval_sec, lineno, err, n);
    if (strcmp(key, "refresh_min_sec") == 0)
        return set_int(key, v, 5, 3600, &c->refresh_min_sec, lineno, err, n);
    if (strcmp(key, "full_refresh_every") == 0)
        return set_int(key, v, 1, 1000, &c->full_refresh_every, lineno, err, n);
    if (strcmp(key, "deep_idle") == 0)
        return set_int(key, v, 0, 1, &c->deep_idle, lineno, err, n);
    if (strcmp(key, "deep_idle_min_sec") == 0)
        return set_int(key, v, 60, 86400, &c->deep_idle_min_sec, lineno, err, n);
    if (strcmp(key, "log_level") == 0) {
        static const char *const names[] = { "error", "warn", "info", "debug" };
        for (int i = 0; i < 4; i++) {
            if (strcasecmp(v, names[i]) == 0) {
                c->log_level = i;
                return 0;
            }
        }
        add_err(err, n, lineno, "log_level: expected error, warn, info or debug");
        return -1;
    }
    LOGW("config line %d: unknown key '%s' ignored", lineno, key);
    return 0;
}

int config_load(pbm_config *c, const char *path, char *err, size_t n)
{
    if (err && n)
        err[0] = '\0';
    FILE *f = fopen(path, "r");
    if (!f) {
        if (errno == ENOENT)
            return 1;
        add_err(err, n, 0, strerror(errno));
        return -1;
    }
    char buf[1024];
    int lineno = 0, bad = 0;
    while (fgets(buf, sizeof buf, f)) {
        lineno++;
        size_t blen = strlen(buf);
        if (blen == sizeof buf - 1 && buf[blen - 1] != '\n' && !feof(f)) {
            int ch; /* drop the rest of an over-long line */
            while ((ch = fgetc(f)) != EOF && ch != '\n')
                ;
            add_err(err, n, lineno, "line too long");
            bad = 1;
            continue;
        }
        char *s = buf;
        if (lineno == 1 && (unsigned char)s[0] == 0xEF && (unsigned char)s[1] == 0xBB &&
            (unsigned char)s[2] == 0xBF)
            s += 3; /* UTF-8 BOM */
        s = trim(s);
        if (*s == '\0' || *s == '#')
            continue;
        char *eq = strchr(s, '=');
        if (!eq) {
            add_err(err, n, lineno, "expected key = value");
            bad = 1;
            continue;
        }
        *eq = '\0';
        char *key = trim(s), *val = trim(eq + 1);
        if (*key == '\0') {
            add_err(err, n, lineno, "missing key");
            bad = 1;
            continue;
        }
        if (apply(c, key, val, lineno, err, n) < 0)
            bad = 1;
    }
    if (ferror(f)) {
        add_err(err, n, lineno + 1, "read error");
        bad = 1;
    }
    fclose(f);
    return bad ? -1 : 0;
}

int config_page_period(const pbm_config *c, int refresh_sec)
{
    int p = refresh_sec > 0 ? refresh_sec : c->poll_interval_sec;
    if (p < c->refresh_min_sec)
        p = c->refresh_min_sec;
    if (p > PBM_PERIOD_MAX)
        p = PBM_PERIOD_MAX;
    return p < 1 ? 1 : p;
}
