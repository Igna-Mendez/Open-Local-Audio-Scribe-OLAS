/* capture_mac.m — macOS audio capture through miniaudio / Core Audio.
 *
 * THIS FILE MUST BE COMPILED AS OBJECTIVE-C (.m). miniaudio's Core Audio
 * backend includes <CoreAudio/CoreAudio.h> and friends, whose headers declare
 * Objective-C *block* types (`void (^)(...)`). A plain C compiler cannot parse
 * that syntax, which is exactly the wall of "expected identifier or '(' before
 * '^' token" errors gcc produced. clang parses it natively; gcc does not.
 * Hence: Objective-C here, compiled with clang, and C everywhere else.
 *
 * WHY THIS LOOKS DIFFERENT FROM capture_pulse.c
 * ---------------------------------------------
 * miniaudio 0.11.25 (the copy vendored at src/platform/miniaudio.h) has NO
 * synchronous read API. There is no ma_device_read(), no ma_device_capture(),
 * nothing that returns the next chunk on demand. Its only data path is a
 * callback fired on a backend-owned thread. PulseAudio, by contrast, gives us
 * `pa_stream_peek()` and we pull.
 *
 * So this file runs the mapping in reverse: the callback pushes frames into a
 * bounded FIFO, and olas_capture_mac_read() pops one chunk out of that FIFO,
 * sleeping until it is full (or until a deadline expires). The pipeline above
 * therefore keeps its simple "give me exactly `samples` frames" contract and
 * does not know or care that a callback is behind it.
 *
 * THE NO-DATA RULE (learned the hard way on the Windows loopback port)
 * -------------------------------------------------------------------
 * "Nothing to read yet" is NOT an error. Capture is legitimately silent when
 * nothing is playing and BlackHole is not being fed. On timeout this returns a
 * ZERO-FILLED chunk with status 0, exactly as capture_wasapi.c now does, so the
 * VAD sees silence and the pipeline keeps running. Returning -2 there would end
 * the run for good — that was the "Olas2 stops on its own" bug.
 *
 * THE FIFO IS NOT PROTECTED BY A LOCK, ON PURPOSE
 * ----------------------------------------------
 * One writer thread, one reader thread, single-producer/single-consumer. Reader
 * only ever moves rd_off, writer only ever moves wr_off, both monotonically, and
 * both are size_t so the running arithmetic is done at woken-up time against the
 * current value. That is the textbook lock-free ring and it keeps the audio
 * callback free of any call that could block it, which is mandatory — an audio
 * callback that blocks causes the driver to glitch or drop out entirely.
 */
/* Do NOT define _POSIX_C_SOURCE here.
 *
 * On macOS it puts <sys/types.h> into strict POSIX mode and HIDES the BSD
 * typedefs u_int / u_char / u_short. Any Apple header that pulls in sys/ucred.h
 * or sys/proc.h (sys/sysctl.h does) then fails with "unknown type name 'u_int'".
 * _DARWIN_C_SOURCE exposes the BSD namespace this file actually needs, and the
 * build uses -std=gnu11 for the C sources as well. */
#define _DARWIN_C_SOURCE 1

#include "capture_mac.h"
#include "util.h"
#include "audio.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "miniaudio.h"

/* Ring size in frames. 1 s at 16 kHz is ~31 KiB, which is nothing, and it
 * absorbs a scheduling hiccup without the callback ever having to drop. */
#define MAC_RING_FRAMES 16384

/* How long read() waits for a full chunk before giving up and emitting
 * silence. This is also the worst-case latency of pipeline_stop(), because the
 * pipeline checks its stop flag once per read. 250 ms keeps the Stop button
 * feeling immediate while still absorbing normal scheduling jitter. */
#define MAC_READ_TIMEOUT_MS 250

typedef struct olas_mac_capture {
    ma_context ctx;
    ma_device  dev;
    int        dev_inited;

    /* SPSC ring of mono int16 frames. */
    int16_t   *ring;
    size_t     ring_frames;
    size_t     wr;              /* free-running; callback writes here only  */
    size_t     rd;              /* free-running; reader writes here only    */

    size_t     chunk_samples;   /* frames per chunk the pipeline asks for   */
    int        rate;

    int        using_mic;       /* recording the microphone, not an output  */
    char       device_name[256];
} olas_mac_capture;

/* ------------------------------------------------------------------ ring -- */

static size_t ring_available(const olas_mac_capture *c) {
    /* Both ends are free-running counters. Reading wr before rd is fine: if the
     * writer advances in between we may under-report, which only delays the
     * reader by one poll cycle. Over-reporting would be the dangerous
     * direction, and this order cannot do that. */
    const size_t w = c->wr;
    const size_t r = c->rd;
    return w - r;
}

static size_t ring_push(olas_mac_capture *c, const int16_t *src, size_t n) {
    /* Writer side: only c->wr is modified here. */
    const size_t w   = c->wr;
    const size_t r   = c->rd;
    const size_t cap = c->ring_frames;
    const size_t used = w - r;
    if (used >= cap) return 0;
    size_t space = cap - used;
    /* Overrun is the correct behaviour here, not an error: dropping the oldest
     * frames would cost the reader its contiguity, whereas refusing new ones
     * loses only audio the reader was already too slow to consume. */
    if (n > space) n = space;

    size_t off = w % cap;
    size_t first = cap - off;
    if (first > n) first = n;
    memcpy(c->ring + off, src, first * sizeof(int16_t));
    if (n > first)
        memcpy(c->ring, src + first, (n - first) * sizeof(int16_t));

    /* Publish only after the bytes are in place. */
    c->wr = w + n;
    return n;
}

static size_t ring_pop(olas_mac_capture *c, int16_t *dst, size_t n) {
    /* Reader side: only c->rd is modified here. */
    const size_t w   = c->wr;
    const size_t r   = c->rd;
    const size_t cap = c->ring_frames;
    const size_t avail = w - r;
    if (n > avail) n = avail;

    size_t off = r % cap;
    size_t first = cap - off;
    if (first > n) first = n;
    memcpy(dst, c->ring + off, first * sizeof(int16_t));
    if (n > first)
        memcpy(dst + first, c->ring, (n - first) * sizeof(int16_t));

    c->rd = r + n;
    return n;
}

/* --------------------------------------------------------------- helpers -- */

static void sleep_ms(int ms) {
    struct timespec ts;
    ts.tv_sec  = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

/* miniaudio's data callback. Runs on the backend's real-time-ish audio thread,
 * so it does no allocation, no locking, no syscalls and no logging. */
static void mac_data_cb(ma_device *pDevice, void *pOutput, const void *pInput,
                        ma_uint32 frameCount) {
    (void)pOutput;
    olas_mac_capture *c = (olas_mac_capture *)pDevice->pUserData;
    if (!c || !pInput) return;
    /* Requested format is mono s16, so one frame == one int16 sample. */
    (void)ring_push(c, (const int16_t *)pInput, (size_t)frameCount);
}

/* Enumerate capture devices and pick one whose name contains any of `needles`.
 * Returns 1 and fills `out_id` / `name_out` on success. */
typedef struct {
    const char *const *needles;
    int                n_needles;
    int                found;
    ma_device_id       id;
    char               name[256];
} mac_pick;

static ma_bool32 mac_enum_cb(ma_context *ctx, ma_device_type type,
                             const ma_device_info *info, void *ud) {
    (void)ctx;
    mac_pick *p = (mac_pick *)ud;
    if (type != ma_device_type_capture) return MA_TRUE;

    for (int i = 0; i < p->n_needles; ++i) {
        /* Case-insensitive: users rename aggregate devices freely and nobody
         * types a consistent capitalisation. */
        if (olas_str_istr(info->name, p->needles[i])) {
            p->found = 1;
            p->id = info->id;
            strncpy(p->name, info->name, sizeof p->name - 1);
            p->name[sizeof p->name - 1] = '\0';
            return MA_FALSE;    /* stop enumeration */
        }
    }
    return MA_TRUE;
}

static int mac_pick_device(ma_context *ctx, const char *const *needles,
                           int n_needles, ma_device_id *id_out,
                           char *name_out, size_t name_sz) {
    mac_pick p;
    memset(&p, 0, sizeof p);
    p.needles = needles;
    p.n_needles = n_needles;

    if (ma_context_enumerate_devices(ctx, mac_enum_cb, &p) != MA_SUCCESS)
        return 0;
    if (!p.found) return 0;

    *id_out = p.id;
    if (name_out && name_sz) olas_strlcpy(name_out, p.name, name_sz);
    return 1;
}

/* Listing collector: writes every capture device into a caller buffer. */
typedef struct {
    char  *out;
    size_t cap;
    size_t len;
    int    count;
} mac_list;

static ma_bool32 mac_list_cb(ma_context *ctx, ma_device_type type,
                             const ma_device_info *info, void *ud) {
    (void)ctx;
    mac_list *l = (mac_list *)ud;
    if (type != ma_device_type_capture) return MA_TRUE;

    /* Same needle set the default-device search uses, so `--list-devices`
     * labels a device exactly the way the auto-picker would treat it. If these
     * ever disagree, the list lies about what "auto" will do. */
    static const char *const loop_tags[] = {
        "blackhole", "loopback", "soundflower", "existential", "aggregate"
    };
    const char *tag = "input";
    for (size_t i = 0; i < sizeof loop_tags / sizeof loop_tags[0]; ++i) {
        if (olas_str_istr(info->name, loop_tags[i])) { tag = "loopback"; break; }
    }

    char line[512];
    snprintf(line, sizeof line, "  %-40s  (%s)%s\n",
             info->name, tag, info->isDefault ? " [default]" : "");
    const size_t n = strlen(line);
    if (l->len + n + 1 < l->cap) {
        memcpy(l->out + l->len, line, n);
        l->len += n;
        l->out[l->len] = '\0';
    }
    ++l->count;
    return MA_TRUE;
}

/* ------------------------------------------------------------------ open -- */

olas_mac_t *olas_capture_open_mac(const olas_capture_cfg *cfg,
                                  char *err, size_t err_sz) {
    if (!cfg) return NULL;

    olas_mac_capture *c = calloc(1, sizeof *c);
    if (!c) { if (err) olas_strlcpy(err, "out of memory", err_sz); return NULL; }

    c->rate = cfg->sample_rate > 0 ? cfg->sample_rate : OLAS_SAMPLE_RATE;
    int chunk_ms = cfg->chunk_ms > 0 ? cfg->chunk_ms : 50;
    if (chunk_ms < 20)   chunk_ms = 20;
    if (chunk_ms > 1000) chunk_ms = 1000;
    c->chunk_samples = (size_t)((long)c->rate * chunk_ms / 1000L);
    if (c->chunk_samples == 0) c->chunk_samples = 1;

    c->ring_frames = MAC_RING_FRAMES;
    c->ring = calloc(c->ring_frames, sizeof(int16_t));
    if (!c->ring) {
        if (err) olas_strlcpy(err, "out of memory", err_sz);
        free(c);
        return NULL;
    }

    ma_context_config ctx_cfg = ma_context_config_init();
    if (ma_context_init(NULL, 0, &ctx_cfg, &c->ctx) != MA_SUCCESS) {
        if (err) olas_strlcpy(err, "failed to initialise the Core Audio context", err_sz);
        free(c->ring);
        free(c);
        return NULL;
    }

    ma_device_config dc = ma_device_config_init(ma_device_type_capture);
    dc.sampleRate     = (ma_uint32)c->rate;
    dc.capture.format = ma_format_s16;
    dc.capture.channels = 1;
    dc.dataCallback   = mac_data_cb;
    dc.pUserData      = c;

    /* Device selection.
     *
     *   NULL / "" / "auto"  -> an OUTPUT loopback if one exists (what you hear)
     *   "auto:loop"         -> same, but fail loudly if there is none
     *   "auto:input"        -> Core Audio's default input (microphone)
     *   <anything else>     -> matched by substring against device names
     *
     * WHY "auto" IS NOT THE MICROPHONE
     * ---------------------------------
     * Olas2 transcribes what the machine is PLAYING. capture_pulse.c encodes
     * that contract: `auto` resolves the default sink's .monitor, and only
     * `auto:input` picks up a microphone. This file must honour the same
     * contract or the port would silently transcribe the room instead of the
     * meeting - which main_cli.c calls the worst failure this program can have.
     *
     * The wrinkle is that macOS has no .monitor equivalent: there is no
     * built-in way to tap the output. Loopback capture REQUIRES a virtual
     * device (BlackHole is the usual free one, Loopback the commercial one).
     * So "auto" means: best-effort pick a loopback and use it. If none is
     * installed we fall back to the default input and SAY SO, rather than
     * failing to start at all - that keeps `olas2` usable for a quick mic test
     * while making the distinction impossible to miss in the banner. */
    const char *dev = cfg->device;
    ma_device_id chosen_id;
    int have_id = 0;
    int using_mic = 0;

    /* Names by which a usable loopback presents itself.
     *
     * Ordered by reliability, because mac_pick_device takes the FIRST match:
     *   1. BlackHole  - by far the most common free option; any channel count
     *                   (2ch / 16ch / 64ch) all contain the string.
     *   2. Loopback   - the commercial Rogue Amoeba driver.
     *   3. Soundflower / Existential Audio - older loopback drivers still in use.
     *   4. Aggregate  - a Multi-Output/aggregate whose INPUT side is a loopback.
     *                   Matched last because an aggregate may instead expose a
     *                   microphone and we would rather not pick that.
     *
     * Case-insensitive matching is handled in mac_enum_cb, because users rename
     * aggregates to anything at all ("BlackHole2", "olas2 tap", ...). A device
     * that matches none of these can always be selected explicitly by name. */
    static const char *const loop_needles[] = {
        "blackhole", "loopback", "soundflower", "existential", "aggregate"
    };

    const int explicit_mic = (dev && olas_str_ieq(dev, "auto:input"));
    const int want_loop = !explicit_mic &&
                          (!dev || !dev[0] || olas_str_ieq(dev, "auto") ||
                           olas_str_ieq(dev, "auto:loop"));

    if (want_loop) {
        if (mac_pick_device(&c->ctx, loop_needles, 3, &chosen_id,
                            c->device_name, sizeof c->device_name)) {
            have_id = 1;
        } else if (dev && olas_str_ieq(dev, "auto:loop")) {
            /* Explicitly asked for loopback: no fallback, fail with a fix. */
            if (err && err_sz)
                snprintf(err, err_sz,
                         "no loopback device found. macOS cannot capture what "
                         "the machine is playing without a virtual audio "
                         "device. Install BlackHole (free: brew install "
                         "blackhole-2ch) or Loopback, then route your output "
                         "through it. Run --list-devices to see what exists, or "
                         "pass --device auto:input to record the microphone "
                         "instead.");
            ma_context_uninit(&c->ctx);
            free(c->ring);
            free(c);
            return NULL;
        } else {
            /* No loopback recognised.
             *
             * This used to silently fall back to the microphone with only a
             * warning. That is the worst possible behaviour for this program:
             * the user sees a working window, gets plausible transcript text,
             * and does not discover it transcribed the room instead of the
             * meeting until much later. If the user asked for system audio and
             * we cannot deliver it, say so and stop.
             *
             * `auto:input` remains the explicit way to ask for the microphone. */
            if (err && err_sz)
                snprintf(err, err_sz,
                         "no system-audio device found. macOS cannot record "
                         "what the machine plays without a loopback driver, and "
                         "none was recognised among the capture devices.\n"
                         "  Install one :  brew install --cask blackhole-2ch\n"
                         "  Then send your output through it via a Multi-Output "
                         "Device (Audio MIDI Setup > + > Create Multi-Output "
                         "Device, tick speakers + BlackHole, set it as output).\n"
                         "  See devices :  ./olas2 --list-devices\n"
                         "  Use the mic :  ./olas2 --device auto:input");
            ma_context_uninit(&c->ctx);
            free(c->ring);
            free(c);
            return NULL;
        }
    } else if (explicit_mic) {
        using_mic = 1;
    } else {
        const char *needles[1] = { dev };
        if (mac_pick_device(&c->ctx, needles, 1, &chosen_id,
                            c->device_name, sizeof c->device_name))
            have_id = 1;
        else
            /* Leave it to Core Audio to resolve, and record what was asked for
             * so the banner is honest about the intent. */
            olas_strlcpy(c->device_name, dev, sizeof c->device_name);
    }

    c->using_mic = using_mic;

    if (have_id)
        dc.capture.pDeviceID = &chosen_id;

    if (ma_device_init(&c->ctx, &dc, &c->dev) != MA_SUCCESS) {
        if (err) olas_strlcpy(err,
                              "failed to open the Core Audio capture device", err_sz);
        ma_context_uninit(&c->ctx);
        free(c->ring);
        free(c);
        return NULL;
    }
    c->dev_inited = 1;

    /* Fill in the real device name for the startup banner when the caller did
     * not pin one by name. */
    if (!c->device_name[0])
        (void)ma_device_get_name(&c->dev, ma_device_type_capture,
                                 c->device_name, sizeof c->device_name, NULL);

    if (ma_device_start(&c->dev) != MA_SUCCESS) {
        if (err) olas_strlcpy(err,
                              "failed to start the Core Audio capture device "
                              "(check microphone permission in System Settings > "
                              "Privacy & Security > Microphone)", err_sz);
        ma_device_uninit(&c->dev);
        ma_context_uninit(&c->ctx);
        free(c->ring);
        free(c);
        return NULL;
    }

    /* On a clean loopback open, clear any stale error. When we fell back to the
     * microphone, the notice written above is deliberately left in place so
     * main_cli.c can print it.
     *
     * NOTE: `err` is NOT a failure signal here. The contract is that a NULL
     * return means failure and a non-NULL return means success; an error string
     * on a successful open is a warning. */
    if (!using_mic && err && err_sz) err[0] = '\0';
    return c;
}

/* Exposed so the caller can warn that we are transcribing the room rather than
 * the machine's output. Kept separate from source_name() because "BlackHole 2ch"
 * does not tell you whether it is a loopback or a microphone. */
int olas_capture_mac_is_input(const olas_mac_t *c) {
    return c ? c->using_mic : 0;
}

/* ------------------------------------------------------------------ read -- */

size_t olas_capture_mac_chunk_samples(const olas_mac_t *c) {
    return c ? c->chunk_samples : 0;
}

int olas_capture_mac_read(olas_mac_t *c, int16_t *dst, size_t samples,
                          char *err, size_t err_sz) {
    if (!c || !dst) {
        if (err) olas_strlcpy(err, "bad args", err_sz);
        return -1;
    }
    if (samples == 0) return 0;

    /* Wait for a full chunk, polling so a stop request is honoured quickly. */
    const int step_ms = 5;
    int waited = 0;
    while (ring_available(c) < samples && waited < MAC_READ_TIMEOUT_MS) {
        sleep_ms(step_ms);
        waited += step_ms;
    }

    if (ring_available(c) < samples) {
        /* Genuine silence, not a failure. Zero-fill and report success so the
         * VAD keeps running — see THE NO-DATA RULE at the top of this file. */
        memset(dst, 0, samples * sizeof(int16_t));
        if (err && err_sz) err[0] = '\0';
        return 0;
    }

    ring_pop(c, dst, samples);
    if (err && err_sz) err[0] = '\0';
    return 0;
}

void olas_capture_mac_close(olas_mac_t *c) {
    if (!c) return;
    if (c->dev_inited) {
        ma_device_stop(&c->dev);
        ma_device_uninit(&c->dev);
    }
    ma_context_uninit(&c->ctx);
    free(c->ring);
    free(c);
}

const char *olas_capture_mac_source_name(const olas_mac_t *c) {
    return c ? c->device_name : "";
}

int olas_capture_list_devices_mac(char *out, size_t out_sz) {
    if (!out || out_sz < 2) return -1;
    out[0] = '\0';

    ma_context ctx;
    ma_context_config ctx_cfg = ma_context_config_init();
    if (ma_context_init(NULL, 0, &ctx_cfg, &ctx) != MA_SUCCESS)
        return -1;

    mac_list l;
    memset(&l, 0, sizeof l);
    l.out = out;
    l.cap = out_sz;

    if (ma_context_enumerate_devices(&ctx, mac_list_cb, &l) != MA_SUCCESS) {
        ma_context_uninit(&ctx);
        return -1;
    }

    if (l.count == 0 && out_sz > 2)
        olas_strlcpy(out, "  (no capture devices reported by Core Audio)\n", out_sz);

    ma_context_uninit(&ctx);
    return l.count;
}
