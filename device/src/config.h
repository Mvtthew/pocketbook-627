/* config.h: pbmonitor.cfg reader (key = value lines). No InkView. */
#ifndef PBM_CONFIG_H
#define PBM_CONFIG_H

#include <stddef.h>

#ifndef PBM_DATA_DIR
#define PBM_DATA_DIR "/mnt/ext1/pbmonitor"
#endif

typedef struct {
    char server_url[256];   /* base URL, no trailing '/' */
    int poll_interval_sec;  /* 5..86400: default refresh for pages without refreshSec */
    int refresh_min_sec;    /* 5..3600: lower limit for a page's refreshSec */
    int full_refresh_every; /* 1..1000 partial updates */
    int log_level;          /* 0 error, 1 warn, 2 info, 3 debug */
    int deep_idle;          /* 0/1: suspend with Wi-Fi off between polls of long-period pages */
    int deep_idle_min_sec;  /* 60..86400: shortest page period that uses deep idle */
} pbm_config;

/* Fill with built-in defaults. */
void config_defaults(pbm_config *c);

/* Read `path` on top of the current values of `c` (call config_defaults
 * first). Returns 0 ok, 1 file missing (values kept), -1 bad line(s): the
 * good lines are applied and `err` (may be NULL) names the bad ones.
 * Unknown keys, removed keys (`mode`, `sse_timeout_sec`) and out-of-range
 * numbers are logged as warnings; numbers are clamped to their range and do
 * not count as bad lines. */
int config_load(pbm_config *c, const char *path, char *err, size_t n);

/* Longest poll period of a page, in seconds. */
#define PBM_PERIOD_MAX 86400

/* Poll period of a page (protocol.md *Polling*): refresh_sec (a page's
 * refreshSec, 0 = none), or c->poll_interval_sec when it is <= 0, clamped
 * to [c->refresh_min_sec, PBM_PERIOD_MAX]; at least 1. */
int config_page_period(const pbm_config *c, int refresh_sec);

/* Write the commented sample config (same text as pbmonitor.cfg.sample).
 * Returns 0 ok, -1 on I/O error. */
int config_write_sample(const char *path);

/* The sample text itself. */
extern const char config_sample_text[];

#endif
