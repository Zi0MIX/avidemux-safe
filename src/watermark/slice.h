#ifndef WATERMARK_SLICE_H
#define WATERMARK_SLICE_H

#include "codec.h"
#include "probe.h"

#define WM_QP 18
#define WM_MAX_PACKET (16u * 1024 * 1024)

/* encoded is the single replacement NAL from x264, without its 4-byte length. */
const char *wm_splice(const WMProbe *probe, const WMSlice *slice, const uint8_t *encoded,
                      uint32_t size, uint8_t **data, uint32_t *length, uint32_t capacity);
#endif
