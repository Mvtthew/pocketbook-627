/* config.h: pbmonitor.cfg reader (key = value lines). No InkView. */
#ifndef PBM_CONFIG_H
#define PBM_CONFIG_H

#include <stddef.h>

#ifndef PBM_DATA_DIR
#define PBM_DATA_DIR "/mnt/ext1/pbmonitor"
#endif

typedef enum { MODE_POLL, MODE_SSE } sync_mode;

typedef struct {
    char server_url[256];   /* base URL, no trailing '/' */
    sync_mode mode;
    int poll_interval_sec;  /* 5..3600 */
    int sse_timeout_sec;    /* 10..600 */
    int full_refresh_every; /* 1..1000 partial updates */
    int log_level;          /* 0 error, 1 warn, 2 info, 3 debug */
} pbm_config;

/* Fill with built-in defaults. */
void config_defaults(pbm_config *c);

/* Read `path` on top of the current values of `c` (call config_defaults
 * first). Returns 0 ok, 1 file missing (values kept), -1 bad line(s): the
 * good lines are applied and `err` (may be NULL) names the bad ones.
 * Unknown keys and out-of-range numbers are logged as warnings; numbers are
 * clamped to their range and do not count as bad lines. */
int config_load(pbm_config *c, const char *path, char *err, size_t n);

/* Write the commented sample config (same text as pbmonitor.cfg.sample).
 * Returns 0 ok, -1 on I/O error. */
int config_write_sample(const char *path);

/* The sample text itself. */
extern const char config_sample_text[];

#endif
