/* net.h: network worker thread (polls the shown page). No InkView.
 * The caller must have called curl_global_init before net_start. */
#ifndef PBM_NET_H
#define PBM_NET_H

#include <pthread.h>

#include "config.h"
#include "shared.h"

/* Start the worker. `cfg` is copied. Returns 0 ok, -1 on error. The worker
 * starts the image worker (map image downloads, shared_t.img_*) and joins
 * it before it ends; if that thread cannot start, img_err says so. */
int net_start(shared_t *sh, const pbm_config *cfg, pthread_t *th);

/* Set stop=1, broadcast, join. Returns within about 1 s, unless the worker
 * is stuck in a blocking DNS lookup (libcurl built without the threaded or
 * c-ares resolver). Stops the image worker too. Leaves conn = CONN_STOPPED. */
void net_stop(shared_t *sh, pthread_t th);

#endif
