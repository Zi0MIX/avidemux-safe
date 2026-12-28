/* A single CABAC slice is split at a macroblock boundary. Keep the existing
 * arithmetic code up to that boundary, then append a new I or P slice.
 * Input and output use MP4 length prefixes. Bit offsets include the NAL header
 * and refer to RBSP bytes, before emulation-prevention bytes are inserted. */
#include "slice.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
    uint8_t *p;
    int pos, limit;
    bool bad;
} Bits;

const char *wm_scan(const uint8_t *p, uint32_t n, WMSlice *out) {
    bool sps = false, pps = false;
    *out = (WMSlice){0};
    if (!p || !n || n > WM_MAX_PACKET)
        return "Invalid or oversized video packet.";
    for (uint32_t pos = 0; pos < n;) {
        if (n - pos < 5)
            return "Truncated H.264 length prefix.";
        const uint8_t *b = p + pos;
        uint32_t size = (uint32_t)b[0] << 24 | b[1] << 16 | b[2] << 8 | b[3];
        if (!size || size > n - pos - 4 || (b[4] & 128))
            return "Invalid H.264 NAL unit.";
        switch (b[4] & 31) {
        case 1:
        case 5:
            if (out->length)
                return "This watermark mode requires one H.264 slice per picture.";
            out->offset = pos;
            out->length = size;
            out->idr = (b[4] & 31) == 5;
            out->has_headers = sps && pps;
            break;
        case 7:
            sps = true;
            break;
        case 8:
            pps = true;
            break;
        case 6:
        case 9:
        case 10:
        case 11:
        case 12:
            break;
        default:
            return "Unsupported partitioned or extended H.264 stream.";
        }
        pos += size + 4;
    }
    return out->length ? NULL : "Missing video picture in an input packet.";
}

static int unescape(const uint8_t *src, int n, uint8_t *dst) {
    int m = 0;
    for (int i = 0; i < n; i++) {
        if (i >= 2 && !src[i - 1] && !src[i - 2] && src[i] == 3)
            continue;
        dst[m++] = src[i];
    }
    return m;
}

static int bit(const uint8_t *p, int i) { return (p[i / 8] >> (7 - i % 8)) & 1; }

static void put(Bits *s, unsigned v) {
    if (s->pos >= s->limit) {
        s->bad = true;
        return;
    }
    int i = s->pos++;
    if (i % 8 == 0)
        s->p[i / 8] = 0;
    s->p[i / 8] |= (v & 1) << (7 - i % 8);
}

static void copy_bits(Bits *s, const uint8_t *p, int from, int to) {
    for (int i = from; i < to; i++)
        put(s, bit(p, i));
}

static int read_ue(Bits *s) {
    int n = 0;
    while (s->pos < s->limit && !bit(s->p, s->pos)) {
        s->pos++;
        n++;
    }
    if (n > 24 || s->pos + n >= s->limit) {
        s->bad = true;
        return -1;
    }
    int value = 0;
    for (int i = 0; i <= n; i++)
        value = 2 * value + bit(s->p, s->pos++);
    return value - 1;
}

static void ue(Bits *s, int v) {
    unsigned code = (unsigned)v + 1;
    int n = 0;
    for (unsigned i = code; i > 1; i >>= 1) {
        put(s, 0);
        n++;
    }
    while (n >= 0)
        put(s, code >> n--);
}

static void align_ones(Bits *s) {
    while (s->pos % 8 && !s->bad)
        put(s, 1);
}

static bool append(Bits *s, const uint8_t *p, int bytes) {
    if (s->bad || s->pos % 8 || bytes < 0 || bytes > (s->limit - s->pos) / 8)
        return false;
    memcpy(s->p + s->pos / 8, p, bytes);
    s->pos += bytes * 8;
    return true;
}

/* Return bytes including the MP4 prefix, or zero when capacity is too small. */
static int emit(const Bits *s, uint8_t *dst, int cap) {
    if (s->bad || s->pos % 8 || cap < 5)
        return 0;
    int at = 4, zeroes = 0;
    for (int i = 0; i < s->pos / 8; i++) {
        uint8_t v = s->p[i];
        if (zeroes == 2 && v <= 3) {
            if (at >= cap)
                return 0;
            dst[at++] = 3;
            zeroes = 0;
        }
        if (at >= cap)
            return 0;
        dst[at++] = v;
        zeroes = v ? 0 : zeroes + 1;
    }
    for (int i = 0; i < 4; i++)
        dst[i] = (at - 4) >> (24 - 8 * i);
    return at;
}

static bool split(const WMProbe *w, uint8_t *raw, int size, Bits *first, Bits *tail) {
    const int *h = w->header;
    if (h[0] < 10 || h[1] <= h[0] || h[2] < h[1] || h[3] < h[2] || h[4] <= h[3] ||
        w->start != ((h[4] + 7) & ~7) || w->start >= size * 8 || w->end < w->start + 9 ||
        w->end > size * 8 || w->range < 256 || w->range > 510 || w->offset < 0 ||
        w->offset >= w->range - 2)
        return false;
    Bits src = {raw, 8, size * 8, false};
    if (read_ue(&src) != 0)
        return false;
    int t = read_ue(&src);
    if (t < 0 || t > 7 || t % 5 > 2 || src.pos != h[0])
        return false;

    /* Types 5..7 promise identical types throughout a picture. Remove that
     * promise, then byte-align again. CABAC starts with the same contexts. */
    if (!append(first, raw, 1))
        return false;
    ue(first, 0);
    ue(first, t % 5);
    copy_bits(first, raw, h[0], h[4]);
    align_ones(first);
    int start = first->pos;
    int n = w->end - w->start;
    if (!append(first, raw + w->start / 8, (n + 7) / 8))
        return false;
    /* H.264 9.3.3.2.3. The final two values in the current range encode
     * end_of_slice_flag = 1. Choose the odd one as the RBSP stop bit.
     * Propagate carry only within the slice data, never into its header. */
    int end = start + n;
    int delta = w->range - 2 - w->offset;
    for (int i = end - 1; delta; --i) {
        if (i < start)
            return false;
        int original = bit(first->p, i);
        int value = original + delta;
        first->p[i / 8] ^= (original ^ (value & 1)) << (7 - i % 8);
        delta = value >> 1;
    }
    int last = (end - 1) / 8;
    uint8_t stop = 1u << (7 - (end - 1) % 8);
    first->p[last] = (first->p[last] & ~(stop - 1)) | stop;

    /* Keep picture identity, POC and reference marking. P slices use exactly
     * one default short-term reference with identity weighting. */
    if (!append(tail, raw, 1))
        return false;
    ue(tail, w->cut);
    ue(tail, w->inter ? 0 : 2);
    copy_bits(tail, raw, h[0], h[1]);
    if (w->inter) {
        if ((raw[0] & 31) == 5 || w->intra)
            return false;
        put(tail, 1); /* override num_ref_idx_l0 */
        ue(tail, 0);
        put(tail, 0); /* no list modifications */
        if (w->weighted) {
            ue(tail, 0);
            ue(tail, 0);
            put(tail, 0);
            put(tail, 0);
        }
    }
    copy_bits(tail, raw, h[2], h[3]);
    if (w->inter)
        ue(tail, 0); /* cabac_init_idc */
    int d = WM_QP - w->init_qp;
    ue(tail, d > 0 ? 2 * d - 1 : -2 * d);
    ue(tail, 1); /* disable filtering at and inside the new slice */
    align_ones(tail);
    return !tail->bad;
}

static bool attach(Bits *tail, uint8_t *raw, int size, bool inter) {
    if (size < 4 || (raw[0] & 31) != (inter ? 1 : 5))
        return false;
    Bits s = {raw, 8, size * 8, false};
    /* Pinned x264 settings: PPS 0, four-bit frame_num, POC type 2,
     * no frame reordering, constant QP and deblocking disabled. */
    if (read_ue(&s) != 0 || read_ue(&s) != (inter ? 5 : 7) || read_ue(&s) != 0)
        return false;
    s.pos += 4;
    if (inter) {
        if (s.pos + 3 > s.limit || bit(raw, s.pos++) || bit(raw, s.pos++) || bit(raw, s.pos++) ||
            read_ue(&s) != 0)
            return false;
    } else {
        if (read_ue(&s) < 0)
            return false;
        s.pos += 2;
    }
    if (read_ue(&s) != 0 || read_ue(&s) != 1)
        return false;
    int hdr = (s.pos + 7) / 8;
    return hdr < size && append(tail, raw + hdr, size - hdr);
}

const char *wm_splice(const WMProbe *w, const WMSlice *sl, const uint8_t *encoded, uint32_t size,
                      uint8_t **data, uint32_t *length, uint32_t capacity) {
    if (!size || size > WM_MAX_PACKET || *length > WM_MAX_PACKET || sl->offset > *length ||
        *length - sl->offset < 4 || sl->length > *length - sl->offset - 4)
        return "Invalid slice size.";
    uint32_t suffix = sl->offset + sl->length + 4;
    uint32_t keep = *length - sl->length - 4;
    if (capacity <= keep)
        return "No output packet space.";
    if (w->header[3] < 0 || w->header[3] > (int)sl->length * 8)
        return "Invalid source header length.";
    uint32_t header = (w->header[3] + 7) / 8 + 32;
    uint32_t buf = sl->length + size + header + 16;
    uint32_t limit = 2 * buf < capacity - keep ? 2 * buf : capacity - keep;
    uint8_t *scratch = malloc(2 * buf);
    uint8_t *result = malloc(keep + limit);
    const char *error = NULL;
    if (!scratch || !result) {
        error = "Out of memory preparing video slices.";
        goto done;
    }
    Bits first = {scratch, 0, (int)(sl->length + 16) * 8, false};
    Bits tail = {scratch + sl->length + 16, 0, (int)(size + header) * 8, false};
    uint8_t *raw = scratch + buf;
    int n = unescape(*data + sl->offset + 4, sl->length, raw);
    if (!split(w, raw, n, &first, &tail)) {
        error = "Could not terminate the original CABAC slice safely.";
        goto done;
    }
    n = unescape(encoded, size, raw);
    if (!attach(&tail, raw, n, w->inter)) {
        error = "Unexpected watermark encoder slice header.";
        goto done;
    }
    memcpy(result, *data, sl->offset);
    int a = emit(&first, result + sl->offset, limit);
    int b = a ? emit(&tail, result + sl->offset + a, limit - a) : 0;
    if (!b) {
        error = "The marked picture does not fit the Avidemux video buffer.";
        goto done;
    }
    memcpy(result + sl->offset + a + b, *data + suffix, *length - suffix);
    *length = keep + a + b;
    free(*data);
    uint8_t *compact = realloc(result, *length);
    *data = compact ? compact : result;
    result = NULL;
done:
    free(scratch);
    free(result);
    return error;
}
