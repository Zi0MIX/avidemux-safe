#ifndef WATERMARK_QUEUE_H
#define WATERMARK_QUEUE_H

#include "codec.h"
#include "../bitstream.h"

typedef struct WMQueue WMQueue;
typedef bool (*WMRead)(void *host, Bits *bits);

/* The read callback is always invoked on the original muxing thread. */
WMQueue *wm_queue_create(const WMLogo *logo, unsigned threads);
bool wm_queue_next(WMQueue *q, WMRead read, void *host, Bits *bits, const char **error);
bool wm_queue_complete(const WMQueue *q);
void wm_queue_destroy(WMQueue *q);

#endif
