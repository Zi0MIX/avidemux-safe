"""Instrument only the private, statically linked FFmpeg 7.1.6 decoder."""

import hashlib
import shutil
import sys
from pathlib import Path


def patch(tree: Path) -> None:
    src = tree / "libavcodec/h264_slice.c"
    if hashlib.sha256(src.read_bytes()).hexdigest() != (
        "6bd232f69ba952a8f2ac351bd04ce289bfff691cb6b2b68cf393f5e588625cef"
    ):
        raise ValueError("Expected unmodified FFmpeg 7.1.6 h264_slice.c")
    refs = tree / "libavcodec/h264_refs.c"
    if hashlib.sha256(refs.read_bytes()).hexdigest() != (
        "94a34f101939a9f3d294c908344080fc42f3334dac967063f9420c2c48b98efe"
    ):
        raise ValueError("Expected unmodified FFmpeg 7.1.6 h264_refs.c")
    s = src.read_text(encoding="utf-8")

    def before(anchor: str, code: str) -> None:
        nonlocal s
        if s.count(anchor) != 1:
            raise ValueError(f"Unexpected decoder context: {anchor}")
        s = s.replace(anchor, code + "\n" + anchor)

    before('#include "cabac.h"', '#include "wm_probe.h"')
    before("    int field_pic_flag, bottom_field_flag;", "    WMProbe *wm = h->avctx->opaque;")
    for tag, anchor in enumerate(
        (
            "    sl->pps_id = get_ue_golomb(&sl->gb);",
            "    sl->redundant_pic_count = 0;",
            "    sl->explicit_ref_marking = 0;",
            "    if (sl->slice_type_nos != AV_PICTURE_TYPE_I && pps->cabac) {",
        )
    ):
        before(anchor, f"    if (wm) wm->header[{tag}] = get_bits_count(&sl->gb);")
    before(
        "    return 0;\n}\n\n/* do all the per-slice initialization",
        """
    if (wm) {
        int rows = (wm->logo_height + sps->crop_bottom + 15) / 16;
        int cols = rows == 1 ? (wm->logo_width + sps->crop_right + 15) / 16 : sps->mb_width;
        wm->header[4] = get_bits_count(&sl->gb);
        wm->width = 16 * sps->mb_width;
        wm->height = 16 * sps->mb_height;
        wm->crop_bottom = sps->crop_bottom;
        wm->crop_right = sps->crop_right;
        wm->logo_width += wm->crop_right;
        wm->logo_right += wm->crop_right;
        wm->cut = sps->mb_width * sps->mb_height - rows * cols;
        wm->init_qp = pps->init_qp;
        wm->transform8 = pps->transform_8x8_mode;
        wm->chroma_offset = pps->chroma_qp_index_offset[0];
        wm->matrix = sps->vui.matrix_coeffs;
        wm->full_range = sps->vui.video_full_range_flag;
        wm->intra = sl->slice_type == AV_PICTURE_TYPE_I;
        wm->weighted = pps->weighted_pred;
        wm->recovery = wm->intra && h->sei.recovery_point.recovery_frame_cnt == 0;
        if (!wm->since_cut && wm->recovery && nal->type != H264_NAL_IDR_SLICE)
            wm->recovery_start = sl->frame_num;

        if (sl->first_mb_addr || !pps->cabac || pps->slice_group_count != 1 ||
            pps->redundant_pic_cnt_present || !pps->deblocking_filter_parameters_present)
            wm->error = "Expected one CABAC slice with deblocking controls.";
        else if (sps->chroma_format_idc != 1 || sps->bit_depth_luma != 8 ||
                 sps->bit_depth_chroma != 8 || !sps->frame_mbs_only_flag ||
                 sps->crop_left || sps->crop_top || sps->crop_right >= 16 || sps->crop_bottom >= 16)
            wm->error = "Expected progressive 8-bit 4:2:0 with only right or bottom padding.";
        else if (sps->scaling_matrix_present || pps->pic_scaling_matrix_present_flag ||
                 pps->chroma_qp_diff || sps->transform_bypass)
            wm->error = "Custom quantization tables and transform bypass are unsupported.";
        else if (wm->cut <= 0 || wm->logo_width > wm->width ||
                 wm->logo_height > wm->height - wm->crop_bottom)
            wm->error = "Watermark does not fit this picture.";
        if (wm->error)
            return AVERROR_INVALIDDATA;
    }
""",
    )
    before(
        "static int decode_slice(struct AVCodecContext *avctx, void *arg)", '#include "wm_motion.h"'
    )
    before(
        "    int lf_x_start = sl->mb_x;",
        """    WMProbe *wm = avctx->opaque;
    int missing = 0;""",
    )
    # H.264 section 9.3. The offset includes up to 16 lookahead bits and a
    # low-set sentinel in this FFmpeg configuration. Only observe decoder state.
    before(
        "        /* realign */\n        align_get_bits(&sl->gb);",
        """
#if CABAC_BITS != 16
#error Unexpected CABAC representation
#endif""",
    )
    anchor = "            eos = get_cabac_terminate(&sl->cabac);"
    if s.count(anchor) != 1:
        raise ValueError("Unexpected CABAC loop")
    s = s.replace(
        anchor,
        """
            if (wm) {
                CABACContext *c = &sl->cabac;
                const uint8_t *prev = c->bytestream;
                int refill = c->range < 258 && !(c->low & 32767);
                int mb = sl->mb_x + sl->mb_y * h->mb_width;
                if (ret >= 0 && mb < wm->cut && wm_uses_stamp(h, sl, wm, mb)) {
                    wm->cut = mb - sl->mb_x;
                    if (!wm->cut) {
                        wm->error = "Motion reaches the first row. No safe selective cut is available.";
                        return AVERROR_INVALIDDATA;
                    }
                }
                if (mb < wm->cut && (mb + 1 == wm->cut || sl->mb_x + 1 == h->mb_width) && c->low) {
                    wm->start = (c->bytestream_start - sl->gb.buffer) * 8;
                    wm->end = (c->bytestream - sl->gb.buffer) * 8 - 16 +
                              ff_ctz(c->low) + missing;
                    wm->offset = c->low >> 17;
                    wm->range = c->range;
                    wm->captured = mb + 1;
                }
                eos = get_cabac_terminate(c);
                /* A checked refill at EOF can consume virtual padding without
                 * advancing the pointer. Account for it without changing c. */
                if (!eos && refill && prev == c->bytestream)
                    missing += 16;
            } else {
                eos = get_cabac_terminate(&sl->cabac);
            }""",
    )
    before(
        "            if (eos || sl->mb_y >= h->mb_height) {",
        """
            if (wm && eos && !sl->mb_x && sl->mb_y == h->mb_height) {
                if (wm->complete || wm_finish_picture(h, wm) < 0)
                    return AVERROR_INVALIDDATA;
                wm->complete = 1;
            }""",
    )
    shutil.copyfile(Path(__file__).with_name("probe.h"), src.with_name("wm_probe.h"))
    shutil.copyfile(Path(__file__).with_name("motion.h"), src.with_name("wm_motion.h"))
    shutil.copyfile(Path(__file__).with_name("reference.h"), src.with_name("reference.h"))
    src.write_text(s, encoding="utf-8", newline="\n")

    # A validated open-GOP cut can discard pictures that precede the cut.
    # Ignore only an unreference of one of those absent pictures. Missing
    # pictures used for prediction and all other failures remain errors.
    s = refs.read_text(encoding="utf-8")
    before('#include "h264dec.h"', '#include "wm_probe.h"')
    before(
        "                if (mmco[i].opcode != MMCO_SHORT2LONG ||",
        """
                const WMProbe *wm = h->avctx->opaque;
                if (wm && wm->recovery_start >= 0 && mmco[i].opcode == MMCO_SHORT2UNUSED) {
                    int mask = (1 << h->ps.sps->log2_max_frame_num) - 1;
                    int before_cut = (wm->recovery_start - frame_num) & mask;
                    if (before_cut > 0 && before_cut <= h->ps.sps->ref_frame_count &&
                        ((frame_num - wm->recovery_start) & mask) > wm->since_cut)
                        continue;
                }""",
    )
    refs.write_text(s, encoding="utf-8", newline="\n")


if __name__ == "__main__":
    patch(Path(sys.argv[1]))
