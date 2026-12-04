/* hostcli.c: run the network worker on the host, act as the UI for the
 * shown page, and print what the UI would see.
 *
 *   pbm_hostcli --url U [--interval N] [--min N] [--page ID]
 *               [--switch-after N ID] [--replay-after N] [--seconds N] [-v]
 *
 * --interval sets poll_interval_sec (period of pages without refreshSec),
 * --min refresh_min_sec (the floor of a page's period). Both are used as
 * given, without the cfg ranges, so tests can poll fast.
 * The shown page is --page from the start (else the first page of the first
 * state), followed by id across states like the app does; --switch-after N
 * ID shows page ID after N seconds (a page turn). Each state taken and each
 * switch goes through shared_show_page, as in main.c, so the map image of
 * the shown page only is downloaded.
 * --replay-after N: from N seconds on, as soon as the shown page's map has a
 * replay_src, ask for its strip once (shared_replay_request, as a tap does).
 *
 * Prints, on each seq change (checked every 200 ms):
 *   STATE v=<version> pages=<p> widgets=<w> page=<id fetched> changed=<0|1>
 *   SHOW <id>         (a --switch-after page turn)
 *   CONN <state> <err>
 *   IMAGE src=<src> w=<w> h=<h> bytes=<n> gray17=<1 if every byte % 17 == 0>
 *   IMGERR <text>     (when the image error text changes; "" = cleared)
 *   REPREQ <src>      (the --replay-after request)
 *   REPLAY src=<src> w=<w> h=<h> frames=<n> bytes=<n*frame bytes> gray4=<1 if
 *                     every unpacked pixel is a multiple of 17 and an odd
 *                     frame's padding nibble is 0>
 *   REPERR <text>     (the replay download failed)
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
    fprintf(stderr, "usage: pbm_hostcli --url U [--interval N] [--min N] [--page ID] "
                    "[--switch-after N ID] [--replay-after N] [--seconds N] [-v]\n");
    exit(2);
}

static void print_replay(const pbm_replay *rp)
{
    int g4 = 1;
    size_t npx = (size_t)rp->w * (size_t)rp->h;
    unsigned char *px = malloc(npx);
    if (!px) {
        printf("REPERR hostcli: out of memory\n");
        return;
    }
    for (int f = 0; f < rp->n && g4; f++) {
        replay_unpack(rp, f, px, rp->w);
        for (size_t i = 0; i < npx; i++)
            if (px[i] % 17) {
                g4 = 0;
                break;
            }
        if (npx % 2 && (rp->data[(size_t)f * rp->frame_bytes + rp->frame_bytes - 1] & 0x0f))
            g4 = 0;
    }
    free(px);
    printf("REPLAY src=%s w=%d h=%d frames=%d bytes=%zu gray4=%d\n", rp->src, rp->w, rp->h,
           rp->n, (size_t)rp->n * rp->frame_bytes, g4);
}

int main(int argc, char **argv)
{
    pbm_config cfg;
    config_defaults(&cfg);
    int seconds = 0, level = PBM_LOG_INFO, have_url = 0, switch_after = -1, replay_after = -1;
    char want[65] = "", switch_to[65] = "";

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
        } else if (!strcmp(a, "--interval")) {
            cfg.poll_interval_sec = atoi(v); i++;
        } else if (!strcmp(a, "--min")) {
            cfg.refresh_min_sec = atoi(v); i++;
        } else if (!strcmp(a, "--page")) {
            snprintf(want, sizeof want, "%s", v); i++;
        } else if (!strcmp(a, "--switch-after")) {
            if (i + 2 >= argc)
                usage();
            switch_after = atoi(v);
            snprintf(switch_to, sizeof switch_to, "%s", argv[i + 2]);
            i += 2;
        } else if (!strcmp(a, "--replay-after")) {
            replay_after = atoi(v); i++;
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
    if (want[0]) { /* shown before any state, as after a restart on that page */
        snprintf(sh.shown_page, sizeof sh.shown_page, "%s", want);
        sh.page_gen++;
    }
    pthread_t th;
    if (net_start(&sh, &cfg, &th) != 0) {
        fprintf(stderr, "net_start failed\n");
        return 1;
    }

    unsigned last_seq = 0;
    conn_state last_conn = (conn_state)-1;
    char last_err[128] = "", last_img_err[128] = "";
    double t_start = mono_now();
    double end = seconds > 0 ? t_start + seconds : 0;
    dash_state *cur = NULL; /* the "UI" state */
    int cur_page = 0;
    while (!g_quit && (end == 0 || mono_now() < end)) {
        usleep(200 * 1000);
        if (switch_after >= 0 && mono_now() - t_start >= switch_after) {
            switch_after = -1;
            snprintf(want, sizeof want, "%s", switch_to);
            printf("SHOW %s\n", want);
            int idx = state_find_page(cur, want);
            if (idx >= 0) {
                cur_page = idx;
                shared_show_page(&sh, cur, cur_page);
            } else { /* no such page (yet): show the id anyway */
                pthread_mutex_lock(&sh.mu);
                snprintf(sh.shown_page, sizeof sh.shown_page, "%s", want);
                sh.page_gen++;
                sh.img_want[0] = '\0';
                sh.rep_want[0] = '\0';
                pthread_cond_broadcast(&sh.cv);
                pthread_mutex_unlock(&sh.mu);
            }
        }
        if (replay_after >= 0 && cur && mono_now() - t_start >= replay_after) {
            const widget_t *mw = state_find_image_on_page(cur, cur_page);
            if (mw && shared_replay_request(&sh, mw) == 0) {
                replay_after = -1;
                printf("REPREQ %s\n", mw->replay_src);
            }
        }
        pthread_mutex_lock(&sh.mu);
        if (sh.seq == last_seq) {
            pthread_mutex_unlock(&sh.mu);
            continue;
        }
        last_seq = sh.seq;
        dash_state *st = sh.pending;
        sh.pending = NULL;
        char st_page[sizeof sh.pending_page];
        memcpy(st_page, sh.pending_page, sizeof st_page);
        int st_changed = sh.pending_page_changed;
        pbm_image *img = sh.img_pending;
        sh.img_pending = NULL;
        char img_err[128];
        memcpy(img_err, sh.img_err, sizeof img_err);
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
            printf("STATE v=%lld pages=%d widgets=%d page=%s changed=%d\n", st->version,
                   st->n_pages, st->n_widgets_all, st_page, st_changed);
            state_free(cur);
            cur = st;
            cur_page = page_follow(cur, want, cur_page);
            if (cur_page < cur->n_pages)
                snprintf(want, sizeof want, "%s", cur->pages[cur_page].id);
            shared_show_page(&sh, cur, cur_page);
        }
        if (img) {
            size_t n = (size_t)img->w * (size_t)img->h;
            int g17 = 1;
            for (size_t i = 0; i < n; i++)
                if (img->px[i] % 17) {
                    g17 = 0;
                    break;
                }
            printf("IMAGE src=%s w=%d h=%d bytes=%zu gray17=%d owner=%s\n", img->src, img->w,
                   img->h, n, g17, img->owner);
            img_free(img);
        }
        pbm_replay *rp = NULL;
        char rep_err[128];
        int rr = shared_replay_take(&sh, &rp, rep_err, sizeof rep_err, NULL);
        if (rr > 0) {
            print_replay(rp);
            replay_free(rp);
        } else if (rr < 0) {
            printf("REPERR %s\n", rep_err);
        }
        if (strcmp(img_err, last_img_err) != 0) {
            printf("IMGERR %s\n", img_err);
            memcpy(last_img_err, img_err, sizeof last_img_err);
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
    state_free(cur);
    curl_global_cleanup();
    log_close();
    return 0;
}
