/* Avidemux owns its stream, audio interleaving and UI. Never call it from
 * a worker. Queue compressed pictures only, in their original decode order. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <process.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "queue.h"

enum {
    MAX_WORKERS = 16,
    MAX_FRAMES = 600,
    INPUT_LIMIT = 8 * 1024 * 1024,
    OUTPUT_LIMIT = 32 * 1024 * 1024
};

typedef struct {
    Bits bits;
    WMSlice slice;
    WMPatch patch;
} Packet;

typedef struct {
    HANDLE thread, start, done;
    LONG stop;
    WMCodec *codec;
    const char *error;
    bool reset;
    unsigned count, sent;
    Packet packets[MAX_FRAMES];
} Worker;

struct WMQueue {
    Worker workers[MAX_WORKERS];
    unsigned lanes, head, queued;
    uint64_t read, sent, resets;
    uint64_t blocks, total, predicted;
    Packet pending;
    bool eof, resume;
};

static unsigned __stdcall worker_main(void *opaque) {
    Worker *w = opaque;
    while (WaitForSingleObject(w->start, INFINITE) == WAIT_OBJECT_0) {
        if (InterlockedCompareExchange(&w->stop, 0, 0))
            break;
        w->error = w->reset ? wm_reset(w->codec) : NULL;
        uint32_t bytes = 0;
        for (unsigned i = 0; i < w->count && !w->error; i++) {
            if (InterlockedCompareExchange(&w->stop, 0, 0))
                return 0;
            Packet *p = w->packets + i;
            Bits *b = &p->bits;
            w->error = wm_rewrite(w->codec, &p->slice, &b->data, &b->len, b->capacity, &p->patch);
            bytes += b->len;
            if (bytes > OUTPUT_LIMIT)
                w->error = "Watermark group exceeds the output memory limit.";
            if (w->error)
                fprintf(stderr, "[MarkedMP4] PTS=%llu: %s\n", (unsigned long long)b->pts, w->error);
        }
        SetEvent(w->done);
    }
    return 0;
}

void wm_queue_destroy(WMQueue *q) {
    if (!q)
        return;
    for (unsigned i = 0; i < q->lanes; i++) {
        Worker *w = q->workers + i;
        InterlockedExchange(&w->stop, 1);
        if (w->start)
            SetEvent(w->start);
    }
    for (unsigned i = 0; i < q->lanes; i++) {
        Worker *w = q->workers + i;
        if (w->thread) {
            WaitForSingleObject(w->thread, INFINITE);
            CloseHandle(w->thread);
        }
        if (w->start)
            CloseHandle(w->start);
        if (w->done)
            CloseHandle(w->done);
        for (unsigned j = w->sent; j < w->count; j++)
            free(w->packets[j].bits.data);
        wm_destroy(w->codec);
    }
    free(q->pending.bits.data);
    printf("[MarkedMP4] read=%llu marked=%llu groups=%llu workers=%u\n",
           (unsigned long long)q->read, (unsigned long long)q->sent, (unsigned long long)q->resets,
           q->lanes);
    printf("[MarkedMP4] encoded_blocks=%llu total_blocks=%llu predicted_slices=%llu\n",
           (unsigned long long)q->blocks, (unsigned long long)q->total,
           (unsigned long long)q->predicted);
    free(q);
}

WMQueue *wm_queue_create(const WMLogo *logo, unsigned threads) {
    SYSTEM_INFO sys;
    GetSystemInfo(&sys);
    if (!threads)
        threads = sys.dwNumberOfProcessors;
    if (threads > MAX_WORKERS)
        threads = MAX_WORKERS;
    if (!threads)
        threads = 1;
    WMQueue *q = calloc(1, sizeof(*q));
    if (!q)
        return NULL;
    q->lanes = threads;
    for (unsigned i = 0; i < threads; i++) {
        Worker *w = q->workers + i;
        w->start = CreateEventW(NULL, FALSE, FALSE, NULL);
        w->done = CreateEventW(NULL, FALSE, FALSE, NULL);
        w->codec = wm_create(logo);
        if (w->start && w->done && w->codec)
            w->thread = (HANDLE)_beginthreadex(NULL, 0, worker_main, w, 0, NULL);
        if (!w->thread) {
            wm_queue_destroy(q);
            return NULL;
        }
    }
    return q;
}

static const char *prefetch(WMQueue *q, WMRead read, void *host, Bits *out) {
    if (q->pending.bits.data || q->eof)
        return NULL;
    Bits b = {.data = out->data, .capacity = out->capacity};
    if (!read(host, &b)) {
        q->eof = true;
        return NULL;
    }
    if (b.len > b.capacity || b.data != out->data || b.capacity != out->capacity)
        return "Invalid buffer returned by the Avidemux copy stream.";
    WMSlice sl;
    const char *error = wm_scan(b.data, b.len, &sl);
    if (error)
        return error;
    if (!q->read && !sl.has_headers)
        return "Missing SPS/PPS at the start of the selected video.";
    uint8_t *copy = malloc(b.len);
    if (!copy)
        return "Cannot buffer the next video packet.";
    memcpy(copy, b.data, b.len);
    b.data = copy;
    q->pending = (Packet){.bits = b, .slice = sl};
    q->read++;
    return NULL;
}

/* Only an actual IDR with parameter sets starts an independent job. Keep
 * non-IDR recovery points in the same decoder. If a long group crosses a
 * batch limit, drain up to that worker and resume it with references intact. */
static const char *fill(WMQueue *q, WMRead read, void *host, Bits *out) {
    while (q->queued < q->lanes && !q->eof) {
        if (q->resume && q->queued)
            break;
        const char *error = prefetch(q, read, host, out);
        if (error || q->eof)
            return error;
        unsigned lane = (q->head + q->queued) % q->lanes;
        Worker *w = q->workers + lane;
        w->reset = !q->resume;
        q->resume = false;
        if (w->reset)
            q->resets++;
        uint32_t bytes = 0;
        do {
            w->packets[w->count++] = q->pending;
            bytes += q->pending.bits.len;
            q->pending.bits.data = NULL;
            error = prefetch(q, read, host, out);
            if (error)
                return error;
            if (q->eof || (q->pending.slice.idr && q->pending.slice.has_headers))
                break;
            if (w->count == MAX_FRAMES || bytes + q->pending.bits.len > INPUT_LIMIT) {
                q->resume = true;
                break;
            }
        } while (true);
        if (!SetEvent(w->start))
            return "Cannot start a watermark job.";
        q->queued++;
    }
    return NULL;
}

bool wm_queue_next(WMQueue *q, WMRead read, void *host, Bits *out, const char **error) {
    const char *failure = fill(q, read, host, out);
    if (failure) {
        *error = failure;
        return false;
    }
    if (!q->queued)
        return false;
    Worker *w = q->workers + q->head;
    if (!w->sent) {
        if (WaitForSingleObject(w->done, INFINITE) != WAIT_OBJECT_0) {
            *error = "Failed waiting for a watermark worker.";
            return false;
        }
        if (w->error) {
            *error = w->error;
            return false;
        }
    }
    Bits b = w->packets[w->sent].bits;
    if (b.len > out->capacity) {
        *error = "Avidemux changed the output buffer size.";
        return false;
    }
    memcpy(out->data, b.data, b.len);
    free(b.data);
    b.data = out->data;
    b.capacity = out->capacity;
    *out = b;
    WMPatch patch = w->packets[w->sent].patch;
    q->blocks += patch.width * patch.height / 256;
    q->total += patch.total;
    q->predicted += patch.inter;
#ifdef WM_CHECK_RECONSTRUCTION
    /* Avidemux logs progress on a separate thread. Emit a complete record
     * in one system call to avoid interleaving through two different CRTs. */
    char row[128];
    DWORD written = 0;
    int n = snprintf(row, sizeof(row), "\n[MarkedMP4] patch %llu %u %u %u\n",
                     (unsigned long long)q->sent, patch.width, patch.height, patch.checksum);
    if (n > 0 && n < (int)sizeof(row))
        WriteFile(GetStdHandle(STD_ERROR_HANDLE), row, n, &written, NULL);
#endif
    q->sent++;
    if (++w->sent == w->count) {
        w->sent = w->count = 0;
        q->queued--;
        if (!q->resume || q->queued)
            q->head = (q->head + 1) % q->lanes;
    }
    return true;
}

bool wm_queue_complete(const WMQueue *q) {
    return q->eof && !q->queued && q->sent && q->sent == q->read;
}
