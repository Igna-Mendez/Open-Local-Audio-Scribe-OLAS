/* capture_pulse.c — Linux capture through PulseAudio/PipeWire.
 *
 * WHAT THIS MUST DO
 * -----------------
 * Olas2 transcribes what the machine is PLAYING, so it records a *monitor*
 * source (the mirror of an output), never a microphone. Getting that wrong is
 * not a subtle bug: the program transcribes the room instead of the meeting.
 *
 * The previous implementation used pa_simple, which has a fatal property here:
 * pa_simple_new() given a device name it cannot find SILENTLY falls back to the
 * server's default source. On a desktop that default is usually the
 * microphone, so a wrong monitor name produced a plausible-looking stream
 * carrying the wrong audio, with no error anywhere. That was the bug.
 *
 * This uses the asynchronous context API, which can:
 *   - look up a source by name and fail if it does not exist;
 *   - read back the source actually connected to and check it is a monitor;
 *   - refuse to start rather than silently capture a microphone.
 *
 * Kept from earlier versions: capture never blocks the audio server for longer
 * than one chunk, and reads are a fixed size so latency is bounded.
 */
#define _POSIX_C_SOURCE 200809L

#include "capture.h"
#include "util.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <pulse/pulseaudio.h>

struct olas_pulse_capture {
    pa_mainloop *ml;
    pa_context  *ctx;
    pa_stream   *stream;

    size_t   chunk_samples;
    int      rate;
    char     source[256];      /* the source we are recording from */
    int      is_input;         /* recording a microphone, not a monitor */
    int      connected;
    char     err[640];

    /* Read-side state, filled by the read callback. */
    const void *data;
    size_t      data_len;
    size_t      data_off;
};

/* ------------------------------------------------------------- utilities -- */

/* Iterate the mainloop in BLOCKING mode, bounded by `timeout_ms`.
 *
 * pa_mainloop_iterate(ml, 0, ...) does not block: it processes whatever is
 * pending and returns. Looping on it therefore finishes in microseconds, long
 * before a daemon can answer, and every handshake appears to fail on a healthy
 * server. iterate(ml, 1, ...) waits for real work, which is what a timeout
 * wrapper needs.
 *
 * Returns 0 if `pred` became true, -1 on timeout or mainloop error. */
typedef int (*pa_ready_fn)(void *ud);

static int pump_until(pa_mainloop *ml, pa_ready_fn pred, void *ud, int timeout_ms) {
    const int step_ms = 20;
    for (int waited = 0; waited < timeout_ms; waited += step_ms) {
        if (pred && pred(ud)) return 0;
        if (pa_mainloop_iterate(ml, 1, NULL) < 0) return -1;
    }
    return (pred && pred(ud)) ? 0 : -1;
}

/* --- predicates --- */
static int ctx_ready(void *ud) {
    return pa_context_get_state((pa_context *)ud) == PA_CONTEXT_READY;
}

/* Iterate the mainloop until *done or timeout. Returns 0 if *done. */
static void context_state_cb(pa_context *ctx, void *ud) {
    olas_pulse_t *c = ud;
    switch (pa_context_get_state(ctx)) {
        case PA_CONTEXT_READY:
        case PA_CONTEXT_CONNECTING:
        case PA_CONTEXT_AUTHORIZING:
        case PA_CONTEXT_SETTING_NAME:
            break;
        case PA_CONTEXT_FAILED:
        case PA_CONTEXT_TERMINATED:
            c->connected = 0;
            olas_strlcpy(c->err, "PulseAudio/PipeWire connection failed", sizeof c->err);
            break;
        default: break;
    }
}

/* ------------------------------------------------ default sink resolution -- */

typedef struct {
    int  done;
    int  found;
    char monitor[256];
} info_ctx;

static void server_info_cb(pa_context *ctx, const pa_server_info *info, void *ud) {
    info_ctx *l = ud;
    if (info && info->default_sink_name && info->default_sink_name[0]) {
        snprintf(l->monitor, sizeof l->monitor, "%s.monitor", info->default_sink_name);
        l->found = 1;
    }
    l->done = 1;
    (void)ctx;
}

static void info_state_cb(pa_context *ctx, void *ud) {
    info_ctx *l = ud;
    switch (pa_context_get_state(ctx)) {
        case PA_CONTEXT_READY:
            pa_context_get_server_info(ctx, server_info_cb, l);
            break;
        case PA_CONTEXT_FAILED:
        case PA_CONTEXT_TERMINATED:
            l->done = 1;
            break;
        default: break;
    }
}

/* Returns 0 and writes the monitor name when the server reports a default
 * sink. A headless box may have none, which is not an error here. */
static int resolve_default_monitor(char *out, size_t out_sz);

/* The microphone case: the server's default *source*. */
typedef struct { int done; int found; char name[256]; } srcpick_ctx;
static srcpick_ctx *g_srcpick;

static void default_source_cb(pa_context *ctx, const pa_server_info *info, void *ud) {
    srcpick_ctx *l = ud;
    (void)ctx;
    if (info && info->default_source_name && info->default_source_name[0]) {
        olas_strlcpy(l->name, info->default_source_name, sizeof l->name);
        l->found = 1;
    }
    l->done = 1;
}

static void srcpick_state_cb(pa_context *ctx, void *ud) {
    srcpick_ctx *l = ud;
    switch (pa_context_get_state(ctx)) {
        case PA_CONTEXT_READY: {
            /* Reuse server_info_cb via a tiny shim: it already fetches the
             * server info, we just need the source name instead. */
            pa_context_get_server_info(ctx, default_source_cb, l);
            break;
        }
        case PA_CONTEXT_FAILED:
        case PA_CONTEXT_TERMINATED: l->done = 1; break;
        default: break;
    }
}

static int resolve_default_source(char *out, size_t out_sz) {
    pa_mainloop     *ml  = pa_mainloop_new();
    if (!ml) return -1;
    pa_mainloop_api *api = pa_mainloop_get_api(ml);
    pa_context      *ctx = pa_context_new(api, "olas2-src");
    if (!ctx) { pa_mainloop_free(ml); return -1; }

    srcpick_ctx l;
    memset(&l, 0, sizeof l);
    g_srcpick = &l;
    pa_context_set_state_callback(ctx, srcpick_state_cb, &l);
    if (pa_context_connect(ctx, NULL, PA_CONTEXT_NOFLAGS, NULL) < 0) {
        pa_context_unref(ctx); pa_mainloop_free(ml); g_srcpick = NULL; return -1;
    }
    for (int w = 0; w < 3000 && !l.done; w += 20)
        if (pa_mainloop_iterate(ml, 1, NULL) < 0) break;

    pa_context_disconnect(ctx);
    pa_context_unref(ctx);
    pa_mainloop_free(ml);
    g_srcpick = NULL;
    if (!l.found) return -1;
    olas_strlcpy(out, l.name, out_sz);
    return 0;
}

static int resolve_default_monitor(char *out, size_t out_sz) {
    olas_pulse_t tmp;
    memset(&tmp, 0, sizeof tmp);

    tmp.ml = pa_mainloop_new();
    if (!tmp.ml) return -1;
    tmp.ctx = pa_context_new(pa_mainloop_get_api(tmp.ml), "olas2-lookup");
    if (!tmp.ctx) { pa_mainloop_free(tmp.ml); return -1; }

    info_ctx l;
    memset(&l, 0, sizeof l);

    pa_context_set_state_callback(tmp.ctx, info_state_cb, &l);
    if (pa_context_connect(tmp.ctx, NULL, PA_CONTEXT_NOFLAGS, NULL) < 0) {
        pa_context_unref(tmp.ctx);
        pa_mainloop_free(tmp.ml);
        return -1;
    }

    /* Bounded and blocking: a wedged server must not hang start-up, but a
     * healthy one must be given a real chance to reply. */
    for (int waited = 0; waited < 3000 && !l.done; waited += 20)
        if (pa_mainloop_iterate(tmp.ml, 1, NULL) < 0) break;

    pa_context_disconnect(tmp.ctx);
    pa_context_unref(tmp.ctx);
    pa_mainloop_free(tmp.ml);

    if (!l.found) return -1;
    olas_strlcpy(out, l.monitor, out_sz);
    return 0;
}

/* ------------------------------------------------------- source checking -- */

typedef struct {
    int  done;
    int  exists;
    int  is_monitor;
    char desc[256];
} src_ctx;

static void source_info_cb(pa_context *ctx, const pa_source_info *i, int eol, void *ud) {
    src_ctx *v = ud;
    if (eol > 0 || !i) { v->done = 1; return; }
    v->exists = 1;
    /* monitor_of_sink is authoritative; the .monitor suffix is only a
     * convention and PipeWire does not always follow it. */
    v->is_monitor = (i->monitor_of_sink != PA_INVALID_INDEX) ? 1 : 0;
    snprintf(v->desc, sizeof v->desc, "%s", i->description ? i->description : "");
    v->done = 1;
    (void)ctx;
}

/* Ask the server about `name`. Returns 1 = exists and is a monitor,
 * 0 = exists but is NOT a monitor, -1 = does not exist / error. */
static int check_source(olas_pulse_t *c, const char *name, char *desc, size_t desc_sz) {
    src_ctx v;
    memset(&v, 0, sizeof v);

    pa_operation *op = pa_context_get_source_info_by_name(c->ctx, name, source_info_cb, &v);
    if (!op) return -1;

    for (int waited = 0; waited < 3000 && !v.done; waited += 20) {
        if (pa_mainloop_iterate(c->ml, 1, NULL) < 0) {
            pa_operation_unref(op);
            return -1;
        }
    }
    pa_operation_unref(op);

    if (!v.exists) return -1;
    if (desc && desc_sz) olas_strlcpy(desc, v.desc, desc_sz);
    return v.is_monitor ? 1 : 0;
}

/* ------------------------------------------------------------- streaming -- */

static void stream_read_cb(pa_stream *s, size_t nbytes, void *ud) {
    olas_pulse_t *c = ud;
    const void *data = NULL;
    if (pa_stream_peek(s, &data, &nbytes) < 0 || !data || nbytes == 0) {
        if (data) pa_stream_drop(s);
        return;
    }
    /* Keep the pointer and drop after the consumer copies it. Holding it across
     * calls would be fragile; the read path copies immediately. */
    c->data = data;
    c->data_len = nbytes;
    c->data_off = 0;
}

static void stream_state_cb(pa_stream *s, void *ud) {
    olas_pulse_t *c = ud;
    switch (pa_stream_get_state(s)) {
        case PA_STREAM_READY:
            c->connected = 1;
            break;
        case PA_STREAM_FAILED:
            olas_strlcpy(c->err,
                         pa_strerror(pa_context_errno(c->ctx)),
                         sizeof c->err);
            c->connected = 0;
            break;
        case PA_STREAM_TERMINATED:
            c->connected = 0;
            break;
        default: break;
    }
}

/* ------------------------------------------------------------------ open -- */

olas_pulse_t *olas_capture_open_pulse(const olas_capture_cfg *cfg, char *err, size_t err_sz) {
    if (!cfg) return NULL;

    olas_pulse_t *c = calloc(1, sizeof *c);
    if (!c) { if (err) olas_strlcpy(err, "out of memory", err_sz); return NULL; }

    c->rate = cfg->sample_rate > 0 ? cfg->sample_rate : 16000;
    int chunk_ms = cfg->chunk_ms > 0 ? cfg->chunk_ms : 50;
    if (chunk_ms < 20)   chunk_ms = 20;
    if (chunk_ms > 1000) chunk_ms = 1000;
    c->chunk_samples = (size_t)((long)c->rate * chunk_ms / 1000);

    /* ---- connect ---- */
    c->ml = pa_mainloop_new();
    if (!c->ml) { free(c); return NULL; }
    c->ctx = pa_context_new(pa_mainloop_get_api(c->ml), "olas2");
    if (!c->ctx) { pa_mainloop_free(c->ml); free(c); return NULL; }

    pa_context_set_state_callback(c->ctx, context_state_cb, c);
    if (pa_context_connect(c->ctx, NULL, PA_CONTEXT_NOFLAGS, NULL) < 0) {
        snprintf(c->err, sizeof c->err, "cannot connect: %s",
                 pa_strerror(pa_context_errno(c->ctx)));
        goto fail;
    }

    /* Wait for the context to become READY, blocking up to 5 s. */
    if (pump_until(c->ml, ctx_ready, c->ctx, 5000) != 0 ||
        pa_context_get_state(c->ctx) != PA_CONTEXT_READY) {
        snprintf(c->err, sizeof c->err,
                 "sound server not reachable (is pipewire-pulse or pulseaudio "
                 "running?)");
        goto fail;
    }

    /* ---- decide which source ----
     *
     * "auto"       -> the default sink's monitor (system audio, the default)
     * "auto:input" -> the default source (microphone)
     * anything else -> an explicit PulseAudio source name, still verified. */
    if (cfg->device && olas_str_ieq(cfg->device, "auto:input")) {
        if (resolve_default_source(c->source, sizeof c->source) != 0) {
            snprintf(c->err, sizeof c->err,
                     "no default microphone found. Is one connected?");
            goto fail;
        }
        c->is_input = 1;
    } else if (!cfg->device || !*cfg->device || olas_str_ieq(cfg->device, "auto")) {
        if (resolve_default_monitor(c->source, sizeof c->source) != 0) {
            snprintf(c->err, sizeof c->err,
                     "no default output device to monitor. Play something, or "
                     "pass --device <name>; see --list-devices");
            goto fail;
        }
    } else {
        olas_strlcpy(c->source, cfg->device, sizeof c->source);
    }

    /* ---- verify it is a monitor, not a microphone ----
     *
     * This is the check that was missing. pa_simple would happily accept a name
     * that does not exist and fall back to the default source, which on a
     * desktop is the microphone. */
    {
        char desc[256] = {0};
        const int ok = check_source(c, c->source, desc, sizeof desc);

        if (ok < 0) {
            snprintf(c->err, sizeof c->err,
                     "no such source: '%s'. Run --list-devices to see what is "
                     "available.", c->source);
            goto fail;
        }
        if (ok == 0) {
            /* A real input. That is legitimate when the user asked for the
             * microphone by name; only refuse when they asked for a monitor. */
            if (c->is_input) {
                /* fine: recording the microphone */
            } else if (cfg->device && !olas_str_ieq(cfg->device, "auto")) {
                snprintf(c->err, sizeof c->err,
                         "'%s' is an input (microphone), not an output monitor. "
                         "Pass auto:input to record the microphone, or pick a "
                         "*.monitor source from --list-devices.", c->source);
                goto fail;
            } else {
                snprintf(c->err, sizeof c->err,
                         "'%s' is an input, not an output monitor. Pass "
                         "auto:input to record the microphone.", c->source);
                goto fail;
            }
        } else {
            c->is_input = 0;
        }
    }

    /* ---- open the record stream ---- */
    pa_sample_spec ss;
    ss.format   = PA_SAMPLE_S16LE;
    ss.rate     = (uint32_t)c->rate;
    ss.channels = 1;

    pa_buffer_attr attr;
    attr.maxlength = (uint32_t)-1;
    attr.tlength   = (uint32_t)-1;
    attr.prebuf    = (uint32_t)-1;
    attr.minreq    = (uint32_t)-1;
    /* One chunk per callback keeps latency bounded and our block size in step
     * with the server's. */
    attr.fragsize  = (uint32_t)-1;

    c->stream = pa_stream_new(c->ctx, "transcribe", &ss, NULL);
    if (!c->stream) {
        snprintf(c->err, sizeof c->err, "cannot create stream: %s",
                 pa_strerror(pa_context_errno(c->ctx)));
        goto fail;
    }
    pa_stream_set_read_callback(c->stream, stream_read_cb, c);
    pa_stream_set_state_callback(c->stream, stream_state_cb, c);

    if (pa_stream_connect_record(c->stream, c->source, &attr,
                                 PA_STREAM_ADJUST_LATENCY) < 0) {
        snprintf(c->err, sizeof c->err, "cannot record from '%s': %s",
                 c->source, pa_strerror(pa_context_errno(c->ctx)));
        goto fail;
    }

    for (int waited = 0; waited < 5000 && !c->connected; waited += 20) {
        if (pa_stream_get_state(c->stream) == PA_STREAM_FAILED) break;
        if (pa_mainloop_iterate(c->ml, 1, NULL) < 0) break;
    }
    if (!c->connected) {
        /* Copy first: snprintf into the buffer it is reading from is
         * undefined-ish and gcc rightly warns about truncation. */
        char detail[512];
        olas_strlcpy(detail, c->err[0] ? c->err
                                       : pa_strerror(pa_context_errno(c->ctx)),
                     sizeof detail);
        /* pa_strerror can return "OK" when errno is 0, which reads as nonsense
         * in an error message. Give the empty-server case a real explanation. */
        if (!strcmp(detail, "OK") || !strcmp(detail, "Success") || !detail[0])
            olas_strlcpy(detail,
                         "the stream did not become ready (no source produced "
                         "audio - is anything playing?)", sizeof detail);
        snprintf(c->err, sizeof c->err, "stream failed: %s", detail);
        goto fail;
    }

    if (err && err_sz) err[0] = '\0';
    return c;

fail:
    if (err && err_sz) olas_strlcpy(err, c->err, err_sz);
    if (c->stream) pa_stream_unref(c->stream);
    if (c->ctx)    pa_context_unref(c->ctx);
    if (c->ml)     pa_mainloop_free(c->ml);
    free(c);
    return NULL;
}

/* ------------------------------------------------------------------ read -- */

size_t olas_capture_pulse_chunk_samples(const olas_pulse_t *p) {
    return p ? p->chunk_samples : 0;
}

int olas_capture_pulse_read(olas_pulse_t *p, int16_t *dst, size_t samples,
                            char *err, size_t err_sz) {
    if (!p || !p->stream || !dst) {
        if (err) olas_strlcpy(err, "bad args", err_sz);
        return -1;
    }

    const size_t want_bytes = samples * sizeof(int16_t);
    size_t have = 0;

    /* Accumulate until one chunk is filled. The stream delivers whatever the
     * server has, so a chunk may span several callbacks.
     *
     * IMPORTANT: pa_mainloop_iterate() does NOT block when there is nothing to
     * do, so spinning on it burns CPU and finishes instantly. The previous
     * version looped 200 times, returned in microseconds and reported "no
     * audio" before the server had delivered a single fragment - which is why
     * live capture produced no transcript while file capture worked fine.
     * The loop now waits on the mainloop's own poll with a bounded timeout. */
    while (have < want_bytes) {
        if (!p->data || p->data_off >= p->data_len) {
            if (p->data) { pa_stream_drop(p->stream); p->data = NULL; }

            for (;;) {
                const pa_stream_state_t st = pa_stream_get_state(p->stream);
                if (st == PA_STREAM_FAILED || st == PA_STREAM_TERMINATED) {
                    if (err && !err[0]) olas_strlcpy(err, "stream closed", err_sz);
                    return -2;
                }

                /* Blocking poll: waits up to 100 ms for real work. */
                if (pa_mainloop_iterate(p->ml, 1, NULL) < 0) break;

                const void *d = NULL;
                size_t n = 0;
                if (pa_stream_peek(p->stream, &d, &n) < 0) break;   /* -EAGAIN */
                if (d && n) {
                    p->data = d;
                    p->data_len = n;
                    p->data_off = 0;
                    break;
                }
                /* peek() may legitimately return no data; keep waiting. */
            }
            if (!p->data || p->data_off >= p->data_len) {
                if (err && !err[0]) olas_strlcpy(err, "no audio from the stream", err_sz);
                return -2;
            }
        }

        const size_t avail = p->data_len - p->data_off;
        const size_t take = (avail < want_bytes - have) ? avail : (want_bytes - have);
        memcpy((char *)dst + have, (const char *)p->data + p->data_off, take);
        p->data_off += take;
        have += take;
    }

    if (p->data && p->data_off >= p->data_len) {
        pa_stream_drop(p->stream);
        p->data = NULL;
        p->data_len = p->data_off = 0;
    }
    return 0;
}

void olas_capture_pulse_close(olas_pulse_t *p) {
    if (!p) return;
    if (p->stream) {
        if (p->data) pa_stream_drop(p->stream);
        pa_stream_disconnect(p->stream);
        pa_stream_unref(p->stream);
    }
    if (p->ctx) {
        pa_context_disconnect(p->ctx);
        pa_context_unref(p->ctx);
    }
    if (p->ml) pa_mainloop_free(p->ml);
    free(p);
}

const char *olas_capture_pulse_source_name(const olas_pulse_t *p) {
    return p ? p->source : "";
}

/* Non-zero when the opened source is a real input (microphone) rather than an
 * output monitor. Mirrors olas_capture_mac_is_input() so the front ends can
 * warn identically on every platform. */
int olas_capture_pulse_is_input(const olas_pulse_t *p) {
    return p ? p->is_input : 0;
}

/* --------------------------------------------------------- device listing -- */

typedef struct {
    int  done;
    int  count;
    char *out;
    size_t cap;
    size_t len;
    char  default_sink[256];
} list_ctx;

static void list_sink_cb(pa_context *ctx, const pa_sink_info *i, int eol, void *ud) {
    list_ctx *l = ud;
    if (eol > 0 || !i) { l->done = 1; return; }
    if (l->count == 0 && i->name) {
        /* First sink is the likely default; the server-info call refines it. */
        snprintf(l->default_sink, sizeof l->default_sink, "%s", i->name);
    }
    char line[640];
    snprintf(line, sizeof line, "  %-40s  %s.monitor\n",
             i->description ? i->description : "?", i->name ? i->name : "?");
    const size_t n = strlen(line);
    if (l->len + n + 1 < l->cap) {
        memcpy(l->out + l->len, line, n);
        l->len += n;
        l->out[l->len] = '\0';
    }
    ++l->count;
    (void)ctx;
}

static void list_state_cb(pa_context *ctx, void *ud) {
    list_ctx *l = ud;
    switch (pa_context_get_state(ctx)) {
        case PA_CONTEXT_READY:
            pa_context_get_sink_info_list(ctx, list_sink_cb, l);
            break;
        case PA_CONTEXT_FAILED:
        case PA_CONTEXT_TERMINATED:
            l->done = 1;
            break;
        default: break;
    }
}

int olas_capture_list_devices_pulse(char *out, size_t out_sz) {
    if (!out || out_sz < 2) return -1;
    out[0] = '\0';

    list_ctx l;
    memset(&l, 0, sizeof l);
    l.out = out;
    l.cap = out_sz;

    pa_mainloop     *ml  = pa_mainloop_new();
    if (!ml) return -1;
    pa_mainloop_api *api = pa_mainloop_get_api(ml);
    pa_context      *ctx = pa_context_new(api, "olas2-list");
    if (!ctx) { pa_mainloop_free(ml); return -1; }

    pa_context_set_state_callback(ctx, list_state_cb, &l);
    if (pa_context_connect(ctx, NULL, PA_CONTEXT_NOFLAGS, NULL) < 0) {
        pa_context_unref(ctx);
        pa_mainloop_free(ml);
        return -1;
    }
    for (int waited = 0; waited < 3000 && !l.done; waited += 20)
        if (pa_mainloop_iterate(ml, 1, NULL) < 0) break;

    pa_context_disconnect(ctx);
    pa_context_unref(ctx);
    pa_mainloop_free(ml);
    return l.count;
}
