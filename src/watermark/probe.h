/* Internal interface to the pinned, statically linked H.264 decoder.
 * AVCodecContext.opaque belongs to exactly one decoding lane. No globals. */
#ifndef WM_PROBE_H
#define WM_PROBE_H
#include "libavutil/frame.h"
#include "reference.h"

typedef struct WMProbe {
    AVFrame *picture;
    AVBufferRef *anchor;
    int logo_width, logo_height, logo_right;
    int header[5]; /* before PPS id, after POC, ref marking start/end, before alignment */
    int width, height, crop_bottom, crop_right;
    int start, end, offset, range; /* CABAC bit positions and arithmetic state */
    int cut, init_qp, transform8, chroma_offset, matrix, full_range;
    int patch_width, patch_height, inter, weighted;
    int captured, complete, intra;
    int recovery;
    int recovery_start, since_cut;
    const char *error;
} WMProbe;

#endif
