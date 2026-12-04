/* sse.h: incremental Server-Sent Events parser (WHATWG rules). No InkView. */
#ifndef PBM_SSE_H
#define PBM_SSE_H

#include <stddef.h>

#define SSE_DEFAULT_MAX_EVENT (1024 * 1024)

/* Called once per dispatched event. `event` is the event type ("message"
 * if none was given), `data` is NUL-terminated and `len` bytes long (it may
 * itself contain NUL bytes), `id` is the last event ID ("" if none). The
 * pointers are valid only during the call. The callback must not call
 * sse_reset or sse_free on the same parser. */
typedef void (*sse_event_cb)(void *ud, const char *event, const char *data, size_t len, const char *id);

typedef struct sse_parser sse_parser;

/* max_event_bytes: limit for one line and for one event's data
 * (0 = SSE_DEFAULT_MAX_EVENT). Returns NULL if out of memory. */
sse_parser *sse_new(sse_event_cb cb, void *ud, size_t max_event_bytes);

/* Feed bytes. Returns 0 ok, -1 overflow or out of memory; after -1 the
 * partial event has been dropped (as by sse_reset) and the connection
 * should be closed. */
int sse_feed(sse_parser *p, const char *buf, size_t n);

long sse_retry_ms(const sse_parser *p);       /* -1 until a retry field */
const char *sse_last_id(const sse_parser *p); /* "" until an id field */

void sse_reset(sse_parser *p); /* drop partial data, keep last_id+retry */
void sse_free(sse_parser *p);

#endif
