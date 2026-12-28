#ifndef WATERMARK_CODEC_H
#define WATERMARK_CODEC_H

#include <stdbool.h>
#include <stdint.h>

/* RGBA, straight alpha. The two dimensions are even, in display pixels. */
typedef struct {
    int width, height, opacity, right;
    uint8_t *rgba;
} WMLogo;

typedef struct {
    uint32_t offset, length;
    bool idr, has_headers;
} WMSlice;

typedef struct {
    uint32_t width, height, total;
    bool inter;
#ifdef WM_CHECK_RECONSTRUCTION
    uint32_t checksum;
#endif
} WMPatch;

typedef struct WMCodec WMCodec;

/* All error strings have static lifetime. No exceptions or asserts across the ABI. */
const char *wm_scan(const uint8_t *p, uint32_t n, WMSlice *slice);
WMCodec *wm_create(const WMLogo *logo);
void wm_destroy(WMCodec *c);
const char *wm_reset(WMCodec *c);
const char *wm_rewrite(WMCodec *c, const WMSlice *slice, uint8_t **data, uint32_t *length,
                       uint32_t capacity, WMPatch *patch);

#endif
