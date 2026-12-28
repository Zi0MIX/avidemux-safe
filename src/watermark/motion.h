/* Compiled only inside the private H.264 decoder, at macroblock granularity.
 * Copying a motion vector that samples previously stamped pixels can leave
 * a trail of letters in an otherwise untouched part of the picture. Stop
 * before the first such block and reconstruct that tail from clean pixels. */
static int wm_uses_stamp(const H264Context *h, const H264SliceContext *sl, const WMProbe *w,
                         int address) {
    int mb = sl->mb_xy;
    unsigned type = h->cur_pic.mb_type[mb];
    int x0 = sl->mb_x * 16;
    int y0 = sl->mb_y * 16;
    if (IS_INTRA(type))
        return 0;

    /* B direct prediction can derive motion from the co-located block in
     * list 1, even if its own vectors don't touch the logo. Our new slice
     * replaces that block's motion information as well as its samples. */
    if (sl->list_count == 2 &&
        (IS_DIRECT(type) || IS_SKIP(type) ||
         (IS_8X8(type) && IS_DIRECT(sl->sub_mb_type[0] | sl->sub_mb_type[1] | sl->sub_mb_type[2] |
                                    sl->sub_mb_type[3])))) {
        const H264Picture *col = sl->ref_list[1][0].parent;
        if (col && col->f->opaque && address >= (intptr_t)col->f->opaque)
            return 1;
    }

    /* Work in 4x4 units. A 16x16 prediction requires just one test per
     * list. Check each vector for subpartitions and bidirectional prediction.
     * Fractional luma uses six taps and chroma uses bilinear interpolation.
     * Treat edge extension past a stamped edge as touching it, too. */
    for (unsigned list = 0; list < sl->list_count; list++) {
        int step = IS_16X16(type) ? 4 : IS_8X8(type) ? 1 : 2;
        if (!USES_LIST(type, list))
            continue;
        for (int j = 0; j < 4; j += step) {
            for (int i = 0; i < 4; i += step) {
                int k = scan8[0] + j * 8 + i;
                int mx, my, x, y;
                if (sl->ref_cache[list][k] < 0)
                    continue;
                mx = sl->mv_cache[list][k][0];
                my = sl->mv_cache[list][k][1];
                y = y0 + j * 4 + (my >> 2);
                if (y + step * 4 + ((my & 3) ? 3 : !!(my & 4)) <=
                    w->height - w->crop_bottom - w->logo_height)
                    continue;
                if (w->crop_bottom && y - ((my & 3) ? 2 : !!(my & 4)) >= w->height - w->crop_bottom)
                    continue;
                x = x0 + i * 4 + (mx >> 2);
                if (x + step * 4 + ((mx & 3) ? 3 : !!(mx & 4)) <= w->width - w->logo_width)
                    continue;
                if (w->logo_right && x - ((mx & 3) ? 2 : !!(mx & 4)) >= w->width - w->logo_right)
                    continue;
                return 1;
            }
        }
    }
    return 0;
}

/* Default list 0 for a progressive P slice starts with the most recent
 * short-term reference. Save the original choice before MMCO processing.
 * The reference is usable only where the previous slice reconstruction is
 * known exactly. All other blocks in the new slice must be intra-coded. */
static int wm_finish_picture(const H264Context *h, WMProbe *w) {
    AVFrame *pic = h->cur_pic_ptr->f;
    int blocks = h->mb_width * h->mb_height - w->cut;
    if (w->cut <= 0 || blocks <= 0 || (blocks > h->mb_width && blocks % h->mb_width))
        return AVERROR_INVALIDDATA;
    w->patch_width = FFMIN(blocks, h->mb_width) * 16;
    w->patch_height = ((blocks + h->mb_width - 1) / h->mb_width) * 16;
    if (!w->intra && !h->ps.pps->constrained_intra_pred && h->short_ref_count > 0) {
        const AVFrame *ref = h->short_ref[0]->f;
        if (ref->opaque_ref && ref->width == pic->width && ref->height == pic->height) {
            w->anchor = av_buffer_ref(ref->opaque_ref);
            if (!w->anchor)
                return AVERROR(ENOMEM);
        }
    }
    if (h->nal_ref_idc) {
        WMReference *ref;
        size_t bytes = (size_t)w->patch_width * w->patch_height * 3 / 2;
        if (pic->opaque || pic->opaque_ref)
            return AVERROR_INVALIDDATA;
        pic->opaque = (void *)(intptr_t)w->cut;
        pic->opaque_ref = av_buffer_alloc(sizeof(*ref) + bytes);
        if (!pic->opaque_ref)
            return AVERROR(ENOMEM);
        ref = (WMReference *)pic->opaque_ref->data;
        ref->width = w->patch_width;
        ref->height = w->patch_height;
    }
    return av_frame_ref(w->picture, pic);
}
