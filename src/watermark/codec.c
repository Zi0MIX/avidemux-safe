/* One instance per worker. FFmpeg never supplies pixels to Avidemux and
 * x264 encodes only the final slice. All timestamps stay with the host. */
#include "slice.h"
#include "libavcodec/avcodec.h"
#ifdef WM_CHECK_RECONSTRUCTION
#include "libavutil/adler32.h"
#endif
#include <x264.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint8_t sample, alpha;
} Blend;

typedef struct {
    x264_t *handle;
    x264_picture_t input;
    int width, height, transform8, chroma_offset;
    int64_t index;
} Encoder;

struct WMCodec {
    WMProbe probe;
    const WMLogo *logo;
    AVCodecContext *decoder;
    AVPacket *packet;
    AVFrame *discard, *picture;
    Encoder cache[7], *encoder;
    int matrix, full_range;
    int64_t index;
    Blend *planes[3];
};

WMCodec *wm_create(const WMLogo *logo) {
    if (!logo || !logo->rgba || logo->width <= 0 || logo->width > 1024 || logo->height <= 0 ||
        logo->height > 64 || (logo->height | logo->width) & 1 || logo->right < 0 ||
        logo->right > 2048 || logo->right % 2 || logo->opacity < 1 || logo->opacity > 100)
        return NULL;
    WMCodec *c = calloc(1, sizeof(*c));
    if (!c)
        return NULL;
    c->logo = logo;
    c->matrix = -1;
    c->packet = av_packet_alloc();
    c->discard = av_frame_alloc();
    c->picture = av_frame_alloc();
    int n = logo->width * logo->height;
    c->planes[0] = malloc(sizeof(Blend) * (n + n / 2));
    if (!c->packet || !c->picture || !c->discard || !c->planes[0]) {
        wm_destroy(c);
        return NULL;
    }
    c->planes[1] = c->planes[0] + n;
    c->planes[2] = c->planes[1] + n / 4;
    return c;
}

static void close_encoder(Encoder *e) {
    if (e->handle) {
        x264_encoder_close(e->handle);
        x264_picture_clean(&e->input);
        *e = (Encoder){0};
    }
}

void wm_destroy(WMCodec *c) {
    if (!c)
        return;
    for (size_t i = 0; i < sizeof(c->cache) / sizeof(*c->cache); i++)
        close_encoder(c->cache + i);
    av_buffer_unref(&c->probe.anchor);
    avcodec_free_context(&c->decoder);
    av_frame_free(&c->picture);
    av_frame_free(&c->discard);
    av_packet_free(&c->packet);
    free(c->planes[0]);
    free(c);
}

const char *wm_reset(WMCodec *c) {
    /* Fresh state for each independent group. SafeMP4 injects the actual SPS
     * and PPS in band. The empty avcC only sets 4-byte AVC length framing. */
    static const uint8_t framing[] = {1, 100, 0, 40, 255, 224, 0};
    av_buffer_unref(&c->probe.anchor);
    av_frame_unref(c->picture);
    avcodec_free_context(&c->decoder);
    AVCodecContext *d = avcodec_alloc_context3(avcodec_find_decoder(AV_CODEC_ID_H264));
    if (!d)
        return "Cannot allocate the H.264 decoder.";
    c->decoder = d;
    d->opaque = &c->probe;
    d->thread_count = 1;
    d->thread_type = 0;
    d->max_pixels = 4096 * 2304;
    d->extradata_size = sizeof(framing);
    d->extradata = av_mallocz(sizeof(framing) + AV_INPUT_BUFFER_PADDING_SIZE);
    if (!d->extradata)
        return "Cannot allocate AVC framing data.";
    memcpy(d->extradata, framing, sizeof(framing));
    d->err_recognition = AV_EF_EXPLODE;
    d->log_level_offset = AV_LOG_VERBOSE - AV_LOG_WARNING;
    if (avcodec_open2(d, d->codec, NULL) < 0)
        return "Cannot initialize the H.264 decoder.";
    c->index = 0;
    c->probe.recovery_start = -1;
    return NULL;
}

static uint8_t rounded(double v) { return v >= 255 ? 255 : v <= 0 ? 0 : (uint8_t)(v + .5); }

/* Convert once per color format. Average alpha-weighted chroma over each
 * 2x2 square, so the hidden RGB of fully transparent pixels cannot bleed. */
static void prepare_overlay(WMCodec *c) {
    const WMLogo *l = c->logo;
    double kr = .2126, kb = .0722;
    if (c->matrix == AVCOL_SPC_SMPTE170M || c->matrix == AVCOL_SPC_BT470BG) {
        kr = .299;
        kb = .114;
    } else if (c->matrix == AVCOL_SPC_BT2020_NCL) {
        kr = .2627;
        kb = .0593;
    }
    for (int y = 0; y < l->height; y += 2) {
        for (int x = 0; x < l->width; x += 2) {
            double u = 0, v = 0;
            int a = 0;
            for (int i = 0; i < 4; i++) {
                int k = (y + i / 2) * l->width + x + i % 2;
                const uint8_t *p = l->rgba + 4 * k;
                double Y = kr * p[0] + (1 - kr - kb) * p[1] + kb * p[2];
                c->planes[0][k] = (Blend){rounded(c->full_range ? Y : 16 + 219 * Y / 255),
                                          (p[3] * l->opacity + 50) / 100};
                u += (p[2] - Y) * p[3] / (2 * (1 - kb));
                v += (p[0] - Y) * p[3] / (2 * (1 - kr));
                a += p[3];
            }
            int k = (y / 2) * (l->width / 2) + x / 2;
            uint8_t alpha = (a * l->opacity + 200) / 400;
            double scale = a ? (c->full_range ? 1 : 224. / 255) / a : 0;
            c->planes[1][k] = (Blend){rounded(128 + u * scale), alpha};
            c->planes[2][k] = (Blend){rounded(128 + v * scale), alpha};
        }
    }
}

static const char *configure_encoder(WMCodec *c) {
    WMProbe *w = &c->probe;
    int width = w->patch_width, height = w->patch_height;
    /* A corner and a few full row counts cover most camera moves. Bound
     * the cache even when a motion vector reaches unusually far up. */
    int slot = width < w->width ? 0 : height / 16;
    int last = sizeof(c->cache) / sizeof(*c->cache) - 1;
    Encoder *e = c->encoder = &c->cache[slot < last ? slot : last];
    if (c->matrix != w->matrix || c->full_range != w->full_range) {
        c->matrix = w->matrix;
        c->full_range = w->full_range;
        prepare_overlay(c);
    }
    if (e->handle && e->width == width && e->height == height && e->transform8 == w->transform8 &&
        e->chroma_offset == w->chroma_offset)
        return NULL;
    close_encoder(e);
    e->width = width;
    e->height = height;
    e->transform8 = w->transform8;
    e->chroma_offset = w->chroma_offset;
    x264_param_t x;
    if (x264_param_default_preset(&x, "veryfast", "zerolatency") < 0)
        return "Cannot initialize the watermark encoder preset.";
    x.i_width = width;
    x.i_height = height;
    x.i_threads = 1;
    x.i_keyint_max = 250;
    x.i_scenecut_threshold = 0;
    x.i_bframe = 0;
    x.i_frame_reference = 1;
    x.i_cabac_init_idc = 0;
    x.analyse.i_weighted_pred = X264_WEIGHTP_NONE;
    x.b_full_recon = 1;
    x.i_csp = X264_CSP_I420;
    x.b_annexb = 0;
    x.b_repeat_headers = 0;
    x.b_cabac = 1;
    x.b_deblocking_filter = 0;
    x.analyse.b_transform_8x8 = w->transform8;
    x.analyse.b_psy = 0;
    x.analyse.i_chroma_qp_offset = w->chroma_offset;
    x.rc.i_rc_method = X264_RC_CQP;
    x.rc.i_qp_constant = WM_QP;
    x.rc.f_ip_factor = 1;
    x.i_log_level = X264_LOG_ERROR;
    e->handle = x264_encoder_open(&x);
    if (!e->handle)
        return "Cannot start the watermark encoder.";
    if (x264_picture_alloc(&e->input, X264_CSP_I420, width, height)) {
        x264_encoder_close(e->handle);
        e->handle = NULL;
        return "Cannot allocate the watermark image.";
    }
    x264_encoder_parameters(e->handle, &x);
    if (x.analyse.b_transform_8x8 != w->transform8 ||
        x.analyse.i_chroma_qp_offset != w->chroma_offset || !x.b_cabac || x.b_deblocking_filter ||
        x.i_bframe || x.i_frame_reference != 1 || x.analyse.i_weighted_pred || x.i_cabac_init_idc)
        return "Encoder cannot match the source picture parameters.";
    return NULL;
}

static const char *render(WMCodec *c) {
    const AVFrame *f = c->picture;
    const WMProbe *w = &c->probe;
    if ((f->format != AV_PIX_FMT_YUV420P && f->format != AV_PIX_FMT_YUVJ420P) ||
        f->width != w->width || f->height != w->height || ((w->crop_bottom | w->crop_right) & 1) ||
        f->decode_error_flags || (f->flags & AV_FRAME_FLAG_CORRUPT))
        return "Invalid or incomplete source picture.";
    const char *error = configure_encoder(c);
    if (error)
        return error;
    Encoder *e = c->encoder;
    for (int p = 0; p < 3; p++) {
        int sub = !!p;
        int width = e->width >> sub, height = e->height >> sub;
        int lw = c->logo->width >> sub, lh = c->logo->height >> sub;
        int x0 = (w->width >> sub) - width;
        int y0 = (w->height >> sub) - height;
        int top = height - (w->crop_bottom >> sub) - lh;
        int right = w->logo_right >> sub;
        if (x0 < 0 || y0 < 0 || top < 0 || width < lw + right || !f->data[p] ||
            f->linesize[p] < (w->width >> sub))
            return "Unsupported picture layout.";
        for (int y = 0; y < height; y++) {
            const uint8_t *src = f->data[p] + (y0 + y) * f->linesize[p] + x0;
            uint8_t *dst = e->input.img.plane[p] + y * e->input.img.i_stride[p];
            memcpy(dst, src, width);
            if (y < top || y >= top + lh)
                continue;
            const Blend *blend = c->planes[p] + (y - top) * lw;
            dst += width - lw - right;
            for (int x = 0; x < lw; x++) {
                int a = blend[x].alpha;
                dst[x] = (dst[x] * (255 - a) + blend[x].sample * a + 127) / 255;
            }
        }
    }
    return NULL;
}

const char *wm_rewrite(WMCodec *c, const WMSlice *sl, uint8_t **data, uint32_t *length,
                       uint32_t capacity, WMPatch *patch) {
    WMProbe *w = &c->probe;
    av_buffer_unref(&w->anchor);
    av_frame_unref(c->picture);
    int recovery_start = w->recovery_start;
    *w = (WMProbe){.picture = c->picture,
                   .logo_width = c->logo->width + c->logo->right,
                   .recovery_start = recovery_start,
                   .since_cut = c->index > 65536 ? 65536 : (int)c->index,
                   .logo_height = c->logo->height,
                   .logo_right = c->logo->right};
    if (!c->decoder || *length > WM_MAX_PACKET || av_new_packet(c->packet, *length))
        return "Cannot allocate compressed video packet.";
    memcpy(c->packet->data, *data, *length);
    int status = avcodec_send_packet(c->decoder, c->packet);
    av_packet_unref(c->packet);
    if (w->error)
        return w->error;
    if (status < 0)
        return "Source H.264 decoding failed. Check the cut and reference frames.";
    while ((status = avcodec_receive_frame(c->decoder, c->discard)) == 0)
        av_frame_unref(c->discard);
    if (w->error)
        return w->error;
    if (status != AVERROR(EAGAIN) || w->cut <= 0 || w->captured != w->cut || w->complete != 1)
        return "Decoder could not identify a complete, supported picture.";
    if (!c->index && !w->intra)
        return "A watermark group must begin with a decodable intra picture.";
    if (!c->index && !sl->idr && !w->recovery)
        return "Select an IDR or a zero-delay recovery point for marker A.";
    const char *error = render(c);
    if (error)
        return error;
    Encoder *e = c->encoder;
    e->input.opaque = w->anchor ? w->anchor->data : NULL;
    e->input.i_type = w->anchor && e->index ? X264_TYPE_P : X264_TYPE_IDR;
    e->input.i_pts = e->index++;
    e->input.i_qpplus1 = WM_QP + 1;
    c->index++;
    x264_picture_t rec;
    x264_nal_t *nal;
    int count;
    if (x264_encoder_encode(e->handle, &nal, &count, &e->input, &rec) <= 0 || count != 1 ||
        nal->i_payload <= 4 ||
        (nal->i_type != NAL_SLICE_IDR &&
         (nal->i_type != NAL_SLICE || rec.i_type != X264_TYPE_P || !w->anchor)))
        return "Expected a single watermark slice with a known reference.";
    w->inter = nal->i_type == NAL_SLICE;
    if (rec.img.i_csp != X264_CSP_NV12 || rec.img.i_plane != 2)
        return "Unexpected reconstruction from the watermark encoder.";
    *patch = (WMPatch){.width = e->width,
                       .height = e->height,
                       .total = w->width * w->height / 256,
                       .inter = w->inter};
#ifdef WM_CHECK_RECONSTRUCTION
    patch->checksum = 1;
    for (int p = 0; p < 2; p++)
        for (int y = 0; y < ((e->height - w->crop_bottom) >> p); y++)
            patch->checksum =
                av_adler32_update(patch->checksum, rec.img.plane[p] + y * rec.img.i_stride[p],
                                  e->width - w->crop_right);
#endif
    if (c->picture->opaque_ref) {
        WMReference *r = (WMReference *)c->picture->opaque_ref->data;
        if (r->width != e->width || r->height != e->height)
            return "Unexpected reconstruction from the watermark encoder.";
        for (int p = 0; p < 2; p++)
            for (int y = 0; y < (r->height >> p); y++)
                memcpy(r->nv12 + (p * r->height + y) * r->width,
                       rec.img.plane[p] + y * rec.img.i_stride[p], r->width);
    }
    return wm_splice(w, sl, nal->p_payload + 4, nal->i_payload - 4, data, length, capacity);
}
