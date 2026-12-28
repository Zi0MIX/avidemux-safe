#ifndef SAFE_MP4_BITSTREAM_H
#define SAFE_MP4_BITSTREAM_H
#include <stdint.h>

/* Version-locked ADMBitstream, shared by both output formats. */
typedef struct {
    uint32_t len, capacity;
    uint8_t *data;
    uint32_t flags, iq, oq;
    uint64_t pts, dts;
} Bits;
_Static_assert(sizeof(Bits) == 48, "Avidemux requires the 64-bit bitstream ABI");
#endif
