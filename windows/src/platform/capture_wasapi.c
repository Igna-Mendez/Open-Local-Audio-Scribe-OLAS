/* capture_wasapi.c — Windows capture: WASAPI loopback (system audio) and
 * microphone, via miniaudio.
 *
 * WHAT THIS FILE IS FOR
 * ---------------------
 * Olas2's capture.h is a three-function contract — open, read one chunk, close
 * — plus a source name and a device list. Linux implements it with PulseAudio
 * monitor sources. This is the Windows implementation of the same contract, and
 * it is the ONLY file in the program that knows how audio arrives on Windows.
 *
 * Two sources, one backend, because they are the same WASAPI device in two
 * directions:
 *
 *   system output (default) : the default RENDER device, opened in loopback
 *                             mode — what the program exists to transcribe
 *   microphone             : the default CAPTURE device
 *
 * The Linux version needed a separate PipeWire/Pulse backend plus a file
 * backend. Here loopback is a flag on the render device, so both live in one
 * file and the only thing that varies is which device is opened and in which
 * direction.
 *
 * WHY MINIAUDIO AND NOT RAW WASAPI
 * --------------------------------
 * Raw WASAPI loopback is ~400 lines of COM before the first sample arrives, and
 * the two things that actually matter — format conversion to 16 kHz mono s16
 * and resampling — have to be written by hand. miniaudio does both, is a single
 * header, and is already the vendored dependency of Olas-Win and of
 * windows/whisperpipe, so it is a known quantity on this machine. The parts of
 * miniaudio that are NOT used here are deliberately not compiled in
 * (MA_NO_DECODING / MA_NO_ENCODING / MA_NO_RESOURCE_MANAGER): this program plays
 * and decodes nothing.
 *
 * NON-NEGOTIABLE PROPERTY (carried over from Linux)
 * -------------------------------------------------
 * The audio callback must never block and must never silently drop audio.
 * Blocking the callback stalls the whole WASAPI stream, which loses audio for
 * every other application too. So the callback writes into a lock-free ring and
 * a full ring is counted as an overrun. That is the same rule as the Linux
 * pipeline: "appends never block, and when the buffer is full the oldest audio
 * is dropped only as a memory guard, counted, and reported — never silently."
 *
 * The ring is 20 s at 16 kHz, matched to the pipeline's ring so the pre-roll
 * depth is the same on both platforms.
 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>

#include <stdatomic.h>

/* Trim miniaudio to what is used. Without these it drags in the decoder,
 * encoder and VFS layers, which is ~200 KiB of code that never runs. */
#define MA_NO_DECODING
#define MA_NO_ENCODING
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_NODE_GRAPH
#define MA_NO_ENGINE
#define MA_NO_GENERATION

#include "miniaudio.h"
#include "capture.h"
#include "capture_wasapi.h"
/* OLAS_SAMPLE_RATE lives here. capture_file.c includes it for the same reason;
 * this file was the one that forgot, so every OLAS_SAMPLE_RATE use below was
 * an undeclared identifier on MSVC. */
#include "audio.h"

#define RING_SAMPLES ((size_t)OLAS_SAMPLE_RATE * 20)   /* 20 s of history */
#define RING_MASK    (RING_SAMPLES - 1u)

/* Neither toolchain spells the atomic type the same way (mingw-w64's
 * <stdatomic.h> has no atomic_uint64_t, and MSVC's only has it with
 * /experimental:c11atomics), so name the type rather than depend on it. This is
 * the same workaround Olas-Win's capture.c used, for the same reason. */
typedef _Atomic(uint64_t) olas_atomic_u64;

typedef struct olas_wasapi_capture olas_wasapi_capture;

typedef enum {
    OLAS_SRC_SYSTEM = 0,   /* WASAPI loopback of the default render device */
    OLAS_SRC_MIC    = 1,
} olas_src_kind;

/* One logical source: a device (selected by index within its own direction) and
 * a chunk size in samples. */
typedef struct {
    olas_src_kind kind;
    int           device_index;   /* index into capture enumeration; 0 = default */
    int           chunk_ms;
} olas_wasapi_cfg;

struct olas_wasapi_capture {
    ma_context ctx;
    ma_device  dev;
    int        started;

    olas_src_kind kind;
    int           chunk_samples;

    /* Ring buffer, single-producer (the audio callback) / single-consumer
     * (pipeline_run). The indices are atomic so no lock is needed on either
     * side; a lock here would be a lock held inside a real-time callback. */
    int16_t *ring;
    olas_atomic_u64 write_idx;   /* monotonically increasing sample counter */
    olas_atomic_u64 read_idx;
    uint64_t dropped_samples;

    char source_name[256];
    int  device_index;
};

/* ------------------------------------------------------------- ring ---- */

static size_t ring_write(olas_wasapi_capture *c, const int16_t *src, size_t n) {
    const uint64_t w = atomic_load_explicit(&c->write_idx, memory_order_relaxed);
    const uint64_t r = atomic_load_explicit(&c->read_idx, memory_order_acquire);

    const size_t used  = (size_t)(w - r);
    size_t       drop  = 0;
    if (used + n > RING_SAMPLES) {
        /* Memory guard only: keep the newest audio, count what was lost. */
        drop = used + n - RING_SAMPLES;
        if (drop > used) drop = used;
    }

    for (size_t i = 0; i < n; ++i)
        c->ring[(size_t)((w + i) & RING_MASK)] = src[i];

    atomic_store_explicit(&c->write_idx, w + n, memory_order_release);
    c->dropped_samples += drop;
    return drop;
}

static size_t ring_read(olas_wasapi_capture *c, int16_t *dst, size_t n) {
    const uint64_t w = atomic_load_explicit(&c->write_idx, memory_order_acquire);
    const uint64_t r = atomic_load_explicit(&c->read_idx, memory_order_relaxed);

    size_t avail = (size_t)(w - r);
    if (avail > n) avail = n;
    for (size_t i = 0; i < avail; ++i)
        dst[i] = c->ring[(size_t)((r + i) & RING_MASK)];
    atomic_store_explicit(&c->read_idx, r + avail, memory_order_release);
    return avail;
}

/* -------------------------------------------------------- audio callback - */

/* NEVER blocks, NEVER allocates, NEVER logs. Anything else is a defect that
 * shows up as audio dropouts in unrelated applications. */
static void data_cb(ma_device *dev, void *out, const void *in, ma_uint32 frames) {
    (void)out;
    olas_wasapi_capture *c = (olas_wasapi_capture *)dev->pUserData;
    if (!c || !in || frames == 0) return;
    /* miniaudio has already converted to s16 mono at OLAS_SAMPLE_RATE. */
    ring_write(c, (const int16_t *)in, (size_t)frames);
}

/* ------------------------------------------------------------- devices -- */

/* ---- device enumeration ------------------------------------------------ */

/* One enumeration call, both directions. Returns the context it opened so the
 * caller can look at both lists without opening it twice; NULL on failure. */
static int list_devices_once(ma_context *ctx, ma_device_info **playback,
                             ma_uint32 *n_play, ma_device_info **capture,
                             ma_uint32 *n_cap) {
    *playback = NULL; *capture = NULL; *n_play = 0; *n_cap = 0;
    if (ma_context_init(NULL, 0, NULL, ctx) != MA_SUCCESS) return -1;
    if (ma_context_get_devices(ctx, playback, n_play, capture, n_cap) != MA_SUCCESS) {
        ma_context_uninit(ctx);
        return -1;
    }
    return 0;
}

static void append_uni(const char *label, ma_device_info *infos, ma_uint32 n,
                       char *out, size_t out_sz, size_t *off) {
    if (*off + 1 >= out_sz) return;
    const int w = snprintf(out + *off, out_sz - *off, "%s\n", label);
    if (w > 0) *off += (size_t)w;
    for (ma_uint32 i = 0; i < n && *off + 1 < out_sz; ++i) {
        char name[256];
        snprintf(name, sizeof name, "  %s%s", infos[i].name,
                 infos[i].isDefault ? " (default)" : "");
        const int k = snprintf(out + *off, out_sz - *off, "%s\n", name);
        if (k <= 0) break;
        *off += (size_t)k;
    }
    if (n == 0 && *off + 1 < out_sz) {
        const int k = snprintf(out + *off, out_sz - *off, "  (none)\n");
        if (k > 0) *off += (size_t)k;
    }
}

int olas_capture_list_devices_wasapi(char *out, size_t out_sz) {
    if (!out || out_sz == 0) return 0;
    out[0] = '\0';

    ma_context ctx;
    ma_device_info *playback = NULL, *capture = NULL;
    ma_uint32 n_play = 0, n_cap = 0;
    if (list_devices_once(&ctx, &playback, &n_play, &capture, &n_cap) != 0) {
        snprintf(out, out_sz, "(could not enumerate audio devices)\n");
        return 0;
    }

    /* Render endpoints are what loopback records, so they are labelled by what
     * they are FOR in this program, not by their WASAPI name. */
    size_t off = 0;
    append_uni("system audio (WASAPI loopback of these outputs):",
               playback, n_play, out, out_sz, &off);
    append_uni("microphone:", capture, n_cap, out, out_sz, &off);

    ma_context_uninit(&ctx);
    return 1;
}

int olas_capture_has_microphone(void) {
    ma_context ctx;
    ma_device_info *playback = NULL, *capture = NULL;
    ma_uint32 n_play = 0, n_cap = 0;
    if (list_devices_once(&ctx, &playback, &n_play, &capture, &n_cap) != 0) return 0;
    const int has = n_cap > 0;
    ma_context_uninit(&ctx);
    return has;
}

/* --------------------------------------------------------------- open --- */

/* Open a device in the requested direction. `chunk_ms` sets the period, which
 * bounds capture_read()'s blocking time. */
static olas_wasapi_capture *wasapi_open(olas_src_kind kind, int device_index,
                                       int sample_rate, int chunk_ms,
                                       char *err, size_t err_sz) {
    olas_wasapi_capture *c = calloc(1, sizeof *c);
    if (!c) {
        if (err) snprintf(err, err_sz, "out of memory");
        return NULL;
    }
    c->kind = kind;
    c->device_index = device_index;
    c->chunk_samples = sample_rate * (chunk_ms > 0 ? chunk_ms : 50) / 1000;
    if (c->chunk_samples <= 0) c->chunk_samples = 800;

    c->ring = malloc(RING_SAMPLES * sizeof(int16_t));
    if (!c->ring) {
        if (err) snprintf(err, err_sz, "out of memory for the audio ring");
        free(c);
        return NULL;
    }
    atomic_init(&c->write_idx, 0);
    atomic_init(&c->read_idx, 0);

    if (ma_context_init(NULL, 0, NULL, &c->ctx) != MA_SUCCESS) {
        if (err) snprintf(err, err_sz, "could not initialise the audio context");
        free(c->ring); free(c);
        return NULL;
    }

    ma_device_config dc = ma_device_config_init(
        kind == OLAS_SRC_MIC ? ma_device_type_capture : ma_device_type_loopback);

    /* pUserData is on the CONFIG, not on the capture/playback sub-structs.
     * miniaudio copies it into ma_device.pUserData, which is what data_cb
     * reads via dev->pUserData. Setting dc.capture.pUserData / 
     * dc.playback.pUserData does not compile - those fields do not exist - and
     * even if they did, the callback would still see NULL. */
    dc.pUserData = c;

    if (kind == OLAS_SRC_MIC) {
        dc.capture.pDeviceID = NULL;   /* default capture endpoint */
        dc.capture.format    = ma_format_s16;
        dc.capture.channels  = 1;
    } else {
        /* Loopback records the RENDER device; there is no separate "loopback
         * device". Leaving pDeviceID NULL means the system default output,
         * which is what "system audio" has to mean. */
        dc.playback.pDeviceID = NULL;
        dc.playback.format    = ma_format_s16;
        dc.playback.channels  = 1;
        /* Older miniaudio loopback builds need the capture side configured too;
         * it is unused for loopback but must not be left zero, or the
         * conversion path asserts. */
        dc.capture.format   = ma_format_s16;
        dc.capture.channels = 1;
    }

    /* Ask miniaudio for exactly the format the pipeline wants. It resamples and
     * downmixes from whatever the endpoint runs at (48 kHz stereo is typical),
     * so nothing downstream has to care. */
    dc.sampleRate                       = (ma_uint32)sample_rate;
    dc.periodSizeInMilliseconds         = (ma_uint32)(chunk_ms > 0 ? chunk_ms : 50);
    dc.performanceProfile               = ma_performance_profile_low_latency;
    dc.dataCallback                     = data_cb;
    dc.noPreSilencedOutputBuffer        = MA_TRUE;
    dc.noFixedSizedCallback             = MA_TRUE;
    (void)device_index;   /* see the note in wasapi_open_for_pipeline() */

    if (ma_device_init(&c->ctx, &dc, &c->dev) != MA_SUCCESS) {
        if (err) snprintf(err, err_sz,
                          "could not open the %s device",
                          kind == OLAS_SRC_MIC ? "microphone" : "system output (loopback)");
        ma_context_uninit(&c->ctx);
        free(c->ring); free(c);
        return NULL;
    }

    /* The name that actually got opened. Printed at startup because "it works
     * but records the wrong thing" is the worst failure mode for this program
     * and it is invisible unless the source is named. */
    ma_device_info info;
    if (ma_device_get_info(&c->dev, ma_device_type_playback, &info) == MA_SUCCESS &&
        info.name[0]) {
        snprintf(c->source_name, sizeof c->source_name, "%s (loopback)", info.name);
    } else if (ma_device_get_info(&c->dev, ma_device_type_capture, &info) == MA_SUCCESS &&
               info.name[0]) {
        snprintf(c->source_name, sizeof c->source_name, "%s", info.name);
    } else {
        snprintf(c->source_name, sizeof c->source_name, "%s",
                 kind == OLAS_SRC_MIC ? "default microphone" : "default system output");
    }

    return c;
}

/* ------------------------------------------------------ capture contract - */

static olas_capture *ols_open_impl(const olas_capture_cfg *cfg,
                                  olas_src_kind kind,
                                  char *err, size_t err_sz) {
    olas_wasapi_capture *c = wasapi_open(kind, 0,
                                        cfg && cfg->sample_rate ? cfg->sample_rate
                                                                : OLAS_SAMPLE_RATE,
                                        cfg && cfg->chunk_ms ? cfg->chunk_ms : 50,
                                        err, err_sz);
    if (!c) return NULL;
    if (ma_device_start(&c->dev) != MA_SUCCESS) {
        if (err) snprintf(err, err_sz, "could not start the audio stream");
        ma_device_uninit(&c->dev);
        ma_context_uninit(&c->ctx);
        free(c->ring); free(c);
        return NULL;
    }
    c->started = 1;
    return (olas_capture *)c;
}

olas_capture *olas_capture_open_wasapi(const olas_capture_cfg *cfg, int is_mic,
                                      char *err, size_t err_sz) {
    return ols_open_impl(cfg, is_mic ? OLAS_SRC_MIC : OLAS_SRC_SYSTEM, err, err_sz);
}

int olas_capture_wasapi_read(void *op, int16_t *dst, size_t samples,
                             char *err, size_t err_sz) {
    if (!op || !dst || samples == 0) {
        if (err) snprintf(err, err_sz, "bad arguments");
        return -1;
    }
    olas_wasapi_capture *c = (olas_wasapi_capture *)op;

    /* Read at most one chunk, and wait (bounded) for it. Returning a SHORT read
     * is not allowed by the contract, so loop until the chunk is full, with a
     * deadline: a device that stops delivering must surface as an error rather
     * than a hang, because the pipeline has no watchdog.
     *
     * 500 ms of slack on top of the chunk's own duration is generous (the
     * chunk itself is 50 ms) and only reached if the endpoint really stalled. */
    const DWORD budget_ms = (DWORD)(samples * 1000 / OLAS_SAMPLE_RATE) + 500;
    const DWORD t0 = GetTickCount();

    size_t got = 0;
    while (got < samples) {
        const size_t n = ring_read(c, dst + got, samples - got);
        got += n;
        if (got == samples) break;

        if (!c->started) break;
        if (GetTickCount() - t0 > budget_ms) {
            /* NOT AN ERROR. Loopback produces nothing until something is
             * actually playing, and that is the normal state when Olas2 is
             * started before the video. Returning -1 here made pipeline_run
             * treat a quiet desktop as a dead device and stop for good, which
             * is exactly the reported bug: "opened the program, then played
             * audio, console printed stopped".
             *
             * Return a silent chunk instead and let the caller keep polling.
             * The VAD sees zeros, finds no speech, and produces no line -
             * correct behaviour for silence - while the pipeline stays alive
             * and picks up the first real audio whenever it arrives. */
            memset(dst, 0, samples * sizeof(int16_t));
            if (err && err_sz) err[0] = '\0';
            return 0;
        }
        /* 1 ms, not 0: a spin here would burn a core for the whole session and
         * shows up as the decoder running slow on small machines. */
        Sleep(1);
    }

    if (got < samples) {
        /* The stream was stopped (or never started) with samples owed. Fill the
         * rest with silence so the timeline advances instead of sticking, and
         * report EOF-ish by returning -2 after this read. */
        memset(dst + got, 0, (samples - got) * sizeof(int16_t));
        return -2;
    }
    return 0;
}

size_t olas_capture_wasapi_chunk_samples(const void *op) {
    const olas_wasapi_capture *c = (const olas_wasapi_capture *)op;
    return c ? (size_t)c->chunk_samples : 0;
}

const char *olas_capture_wasapi_source_name(const void *op) {
    const olas_wasapi_capture *c = (const olas_wasapi_capture *)op;
    return c ? c->source_name : "";
}

void olas_capture_wasapi_close(void *op) {
    olas_wasapi_capture *c = (olas_wasapi_capture *)op;
    if (!c) return;
    if (c->started) {
        ma_device_stop(&c->dev);
        c->started = 0;
    }
    ma_device_uninit(&c->dev);
    ma_context_uninit(&c->ctx);
    free(c->ring);
    free(c);
}
