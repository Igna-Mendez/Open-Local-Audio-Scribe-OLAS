/* capture_file.c — capture from a WAV file instead of a sound server.
 *
 * Two reasons this exists rather than being debug scaffolding:
 *
 *  1. It lets the whole pipeline (segmentation, engine, sinks, timing) be
 *     tested on a fixed input with reproducible results. Every accuracy and
 *     latency claim about Olas2 can then be re-run by anyone, on any machine,
 *     without a sound card. That is the difference between a measurement and an
 *     anecdote.
 *  2. It is the one capture path that builds on a machine without PulseAudio
 *     development headers, which is common on CI and in containers. The engine
 *     must be compilable and testable there.
 *
 * Selected with --device file:<path.wav>  (or --wav <path>).
 *
 * Conversion is deliberately simple: average the channels, then linear-resample
 * to 16 kHz. It is not the best resampler, but every measurement uses the same
 * one, so comparisons stay fair, and real audio from PipeWire is already 16 kHz
 * mono and never goes through this at all.
 */
#define _POSIX_C_SOURCE 200809L

#include "capture.h"
#include "audio.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 64-bit file offsets on both toolchains: a 2 GiB+ WAV (a two-hour meeting) is
 * the normal case for --wav, and a 32-bit long would silently fail the seek
 * partway through it. */
#ifdef _WIN32
#  define olas_fseek _fseeki64
#  define olas_ftell _ftelli64
typedef long long olas_off_t;
#else
#  define olas_fseek fseeko
#  define olas_ftell ftello
typedef off_t olas_off_t;
#endif

struct olas_file_capture {
    FILE    *f;
    int      channels;
    int      rate;
    int      bits;
    olas_off_t data_off;
    olas_off_t data_len;
    olas_off_t total_frames;

    size_t   chunk_samples;

    /* Resampler state: position in source frames (fractional). */
    double   step;
    double   pos;

    /* One source frame scratch, sized for up to 8 channels. */
    int16_t  frame[8];
};

static int parse_wav(olas_file_capture *c, char *err, size_t err_sz) {
    unsigned char hdr[12];
    if (fread(hdr, 1, 12, c->f) != 12 || memcmp(hdr, "RIFF", 4) ||
        memcmp(hdr + 8, "WAVE", 4)) {
        if (err) olas_strlcpy(err, "not a RIFF/WAVE file", err_sz);
        return -1;
    }

    c->channels = 1;
    c->bits = 16;
    c->rate = 16000;
    c->data_off = (olas_off_t)-1;
    c->data_len = 0;

    for (;;) {
        unsigned char ck[8];
        if (fread(ck, 1, 8, c->f) != 8) break;
        const olas_off_t here = (olas_off_t)olas_ftell(c->f);
        const uint32_t sz = (uint32_t)ck[4] | ((uint32_t)ck[5] << 8) |
                            ((uint32_t)ck[6] << 16) | ((uint32_t)ck[7] << 24);
        if (!memcmp(ck, "fmt ", 4)) {
            unsigned char f16[16];
            if (sz < 16 || fread(f16, 1, 16, c->f) != 16) break;
            c->channels = (int)(f16[2] | (f16[3] << 8));
            c->rate     = (int)((uint32_t)f16[4] | ((uint32_t)f16[5] << 8) |
                                ((uint32_t)f16[6] << 16) | ((uint32_t)f16[7] << 24));
            c->bits     = (int)(f16[14] | (f16[15] << 8));
            if (olas_fseek(c->f, here + (olas_off_t)sz + (olas_off_t)(sz & 1), SEEK_SET) != 0) break;
        } else if (!memcmp(ck, "data", 4)) {
            c->data_off = here;
            c->data_len = (olas_off_t)sz;
            break;
        } else {
            if (olas_fseek(c->f, here + (olas_off_t)sz + (olas_off_t)(sz & 1), SEEK_SET) != 0) break;
        }
    }

    if (c->data_off < 0 || c->data_len <= 0) {
        if (err) olas_strlcpy(err, "WAV has no data chunk", err_sz);
        return -1;
    }
    if (c->bits != 16) {
        if (err) olas_strlcpy(err, "only 16-bit PCM WAV is supported", err_sz);
        return -1;
    }
    if (c->channels < 1 || c->channels > 8) {
        if (err) olas_strlcpy(err, "unsupported channel count", err_sz);
        return -1;
    }
    if (c->rate <= 0) {
        if (err) olas_strlcpy(err, "unsupported sample rate", err_sz);
        return -1;
    }
    c->total_frames = c->data_len / ((olas_off_t)c->channels * 2);
    return 0;
}

olas_file_capture *olas_capture_open_file(const char *path, int chunk_ms,
                                     char *err, size_t err_sz) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        if (err) snprintf(err, err_sz, "cannot open %s", path);
        return NULL;
    }
    olas_file_capture *c = calloc(1, sizeof *c);
    if (!c) { fclose(f); if (err) olas_strlcpy(err, "out of memory", err_sz); return NULL; }
    c->f = f;

    if (parse_wav(c, err, err_sz) != 0) { fclose(f); free(c); return NULL; }

    int ms = chunk_ms > 0 ? chunk_ms : 50;
    if (ms < 20) ms = 20;
    if (ms > 1000) ms = 1000;
    c->chunk_samples = (size_t)((long)OLAS_SAMPLE_RATE * ms / 1000);

    c->step = (double)c->rate / (double)OLAS_SAMPLE_RATE;
    c->pos  = 0.0;
    return c;
}

size_t olas_capture_file_chunk_samples(const olas_file_capture *c) {
    return c ? c->chunk_samples : 0;
}

/* Produces exactly `samples` int16 samples, or fewer at EOF (then -1 next time).
 * Returns 0 on success, -1 on error, -2 on EOF with nothing more to give. */
int olas_capture_file_read(olas_file_capture *c, int16_t *dst, size_t samples,
                           char *err, size_t err_sz) {
    if (!c || !c->f || !dst) return -1;
    if (c->pos >= (double)c->total_frames) return -2;

    const olas_off_t frame_bytes = (olas_off_t)c->channels * 2;
    size_t produced = 0;

    while (produced < samples) {
        if (c->pos >= (double)c->total_frames) break;

        /* Nearest-frame addressing: at 16 kHz in (the normal case) step == 1.0
         * so this is an exact read. When converting, nearest-neighbour is
         * honest and deterministic. */
        const olas_off_t idx = (olas_off_t)(c->pos + 0.5);
        if (idx >= c->total_frames) break;

        if (olas_fseek(c->f, c->data_off + idx * frame_bytes, SEEK_SET) != 0) {
            if (err) olas_strlcpy(err, "seek failed", err_sz);
            return -1;
        }
        if (fread(c->frame, 2, (size_t)c->channels, c->f) != (size_t)c->channels) {
            if (err) olas_strlcpy(err, "short read", err_sz);
            return -1;
        }

        int acc = 0;
        for (int ch = 0; ch < c->channels; ++ch) acc += c->frame[ch];
        dst[produced++] = (int16_t)(acc / c->channels);

        c->pos += c->step;
    }

    /* Pad a short final chunk with silence so the VAD sees a clean block rather
     * than a truncated one. */
    while (produced < samples) dst[produced++] = 0;
    return 0;
}

void olas_capture_file_close(olas_file_capture *c) {
    if (!c) return;
    if (c->f) fclose(c->f);
    free(c);
}
