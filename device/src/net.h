/* net.h: network worker thread (poll or SSE). No InkView.
 * The caller must have called curl_global_init before net_start. */
#ifndef PBM_NET_H
#define PBM_NET_H

#include <pthread.h>

#include "config.h"
#include "shared.h"

/* Start the worker. `cfg` is copied. Returns 0 ok, -1 on error. */
int net_start(shared_t *sh, const pbm_config *cfg, pthread_t *th);

/* Set stop=1, broadcast, join. Returns within about 1 s, unless the worker
 * is stuck in a blocking DNS lookup (libcurl built without the threaded or
 * c-ares resolver). Leaves conn = CONN_STOPPED. */
void net_stop(shared_t *sh, pthread_t th);

#endif
