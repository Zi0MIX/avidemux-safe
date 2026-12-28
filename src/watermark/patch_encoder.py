"""Constrain the private x264 build to zero-motion residual or intra coding."""

import hashlib
import shutil
import sys
from pathlib import Path


def patch(tree: Path) -> None:
    src = tree / "encoder/analyse.c"
    if hashlib.sha256(src.read_bytes()).hexdigest() != (
        "4f001999b9ba9fda55b6b2818ceba151ea65ab67e8da0dc26b082ef1b579da96"
    ):
        raise ValueError("Expected unmodified x264 31e19f9 encoder/analyse.c")
    s = src.read_text(encoding="utf-8")
    anchor = "    mb_analyse_init( h, &analysis, h->mb.i_qp );"
    if s.count(anchor) != 1:
        raise ValueError("Unexpected x264 analysis context")
    shutil.copyfile(Path(__file__).with_name("reference.h"), src.with_name("wm_reference.h"))
    s = '#include "wm_reference.h"\n' + s.replace(
        anchor,
        anchor
        + """
    /* The encoder crop may change between pictures. Its internal reference
     * is not the stream reference. Allow only a co-located 16x16 prediction
     * within a known reconstructed rectangle from the real H.264 DPB. Load
     * that exact NV12 block. Integer zero motion needs no filtered planes,
     * edge extension or motion search outside the coded rectangle. */
    if( h->sh.i_type == SLICE_TYPE_P )
    {
        const WMReference *r = h->fenc->opaque;
        if( r && h->i_ref[0] == 1 )
        {
            int x = r->width  - h->param.i_width  + 16 * h->mb.i_mb_x;
            int y = r->height - h->param.i_height + 16 * h->mb.i_mb_y;
            if( x >= 0 && y >= 0 && x + 16 <= r->width && y + 16 <= r->height )
            {
                for( int p = 0; p < 2; p++ )
                {
                    uint8_t *dst = h->mb.pic.p_fref[0][0][p * 4];
                    const uint8_t *src = r->nv12 + (p * r->height + (y >> p)) * r->width + x;
                    for( int j = 0; j < (16 >> p); j++ )
                        memcpy( dst + j * h->mb.pic.i_stride[p], src + j * r->width, 16 );
                }
                /* Prefer intra on large changes. x264 handles quantization,
                 * zero-residual skip, reconstruction and CABAC as usual. */
                if( h->pixf.mbcmp[PIXEL_16x16]( h->mb.pic.p_fenc[0], FENC_STRIDE,
                       h->mb.pic.p_fref[0][0][0], h->mb.pic.i_stride[0] ) < 1200 )
                {
                    h->mb.i_type = P_L0;
                    h->mb.i_partition = D_16x16;
                    x264_macroblock_cache_ref( h, 0, 0, 4, 4, 0, 0 );
                    x264_macroblock_cache_mv( h, 0, 0, 4, 4, 0, 0 );
                    return;
                }
            }
        }
        goto intra_analysis;
    }
""",
    )
    src.write_text(s, encoding="utf-8", newline="\n")


if __name__ == "__main__":
    patch(Path(sys.argv[1]))
