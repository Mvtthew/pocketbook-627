/* hostcli.c: run the network worker on the host and print what the UI
 * would see.
 *
 *   pbm_hostcli --url U --mode poll|sse [--interval N] [--timeout N]
 *               [--seconds N] [-v]
 *
 * Prints, on each seq change (checked every 200 ms):
 *   STATE v=<version> pages=<p> widgets=<w>
 *   CONN <state> <err>
 * and at the end: STOPPED ms=<time net_stop took>.
 * -v logs at debug level to stderr (default: info). */
#include <curl/curl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "config.h"
#include "log.h"
#include "net.h"
#include "shared.h"
#include "state.h"

static volatile sig_atomic_t g_quit;
static void on_sig(int s) { (void)s; g_quit = 1; }

static void usage(void)
{
    fprintf(stderr, "usage: pbm_hostcli --url U --mode poll|sse [--interval N] [--timeout N] "
                    "[--seconds N] [-v]\n");
    exit(2);
}

int main(int argc, char **argv)
{
    pbm_config cfg;
    config_defaults(&cfg);
    int seconds = 0, level = PBM_LOG_INFO, have_url = 0;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *v = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(a, "-v")) {
            level = PBM_LOG_DEBUG;
        } else if (!v) {
            usage();
        } else if (!strcmp(a, "--url")) {
            snprintf(cfg.server_url, sizeof cfg.server_url, "%s", v);
            have_url = 1; i++;
        } else if (!strcmp(a, "--mode")) {
            if (!strcmp(v, "poll")) cfg.mode = MODE_POLL;
            else if (!strcmp(v, "sse")) cfg.mode = MODE_SSE;
            else usage();
            i++;
        } else if (!strcmp(a, "--interval")) {
            cfg.poll_interval_sec = atoi(v); i++;
        } else if (!strcmp(a, "--timeout")) {
            cfg.sse_timeout_sec = atoi(v); i++;
        } else if (!strcmp(a, "--seconds")) {
            seconds = atoi(v); i++;
        } else {
            usage();
        }
    }
    if (!have_url)
        usage();

    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    setvbuf(stdout, NULL, _IOLBF, 0);

    log_open(NULL, level);
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != 0) {
        fprintf(stderr, "curl_global_init failed\n");
        return 1;
    }

    shared_t sh;
    shared_init(&sh, 1);
    pthread_t th;
    if (net_start(&sh, &cfg, &th) != 0) {
        fprintf(stderr, "net_start failed\n");
        return 1;
    }

    unsigned last_seq = 0;
    conn_state last_conn = (conn_state)-1;
    char last_err[128] = "";
    double end = seconds > 0 ? mono_now() + seconds : 0;
    while (!g_quit && (end == 0 || mono_now() < end)) {
        usleep(200 * 1000);
        pthread_mutex_lock(&sh.mu);
        if (sh.seq == last_seq) {
            pthread_mutex_unlock(&sh.mu);
            continue;
        }
        last_seq = sh.seq;
        dash_state *st = sh.pending;
        sh.pending = NULL;
        conn_state conn = sh.conn;
        char err[128];
        memcpy(err, sh.err, sizeof err);
        pthread_mutex_unlock(&sh.mu);

        if (conn != last_conn || strcmp(err, last_err) != 0) {
            printf("CONN %s %s\n", conn_state_name(conn), err);
            last_conn = conn;
            memcpy(last_err, err, sizeof last_err);
        }
        if (st) {
            printf("STATE v=%lld pages=%d widgets=%d\n", st->version, st->n_pages,
                   st->n_widgets_all);
            state_free(st);
        }
    }

    double t0 = mono_now();
    net_stop(&sh, th);
    int ms = (int)((mono_now() - t0) * 1000);
    pthread_mutex_lock(&sh.mu);
    printf("CONN %s %s\n", conn_state_name(sh.conn), sh.err);
    pthread_mutex_unlock(&sh.mu);
    printf("STOPPED ms=%d\n", ms);
    shared_destroy(&sh);
    curl_global_cleanup();
    log_close();
    return 0;
}
