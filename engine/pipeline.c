/* pipeline.c — the shared capture -> VAD -> engine -> sink loop.
 *
 * This is the code that was in main_cli.c, moved here so the CLI and the GTK UI
 * run the *same* thing. Two front ends that reimplement segmentation will drift
 * apart, and the drift shows up as "the window is worse than the terminal",
 * which is impossible to debug.
 *
 * Two threads:
 *   main      : capture 50 ms blocks, run the VAD, feed the segmenter
 *   decoder   : pop whole utterances, run the engine, push to the sink
 *
 * The queue between them is bounded. When it fills, the OLDEST utterance is
 * dropped and counted: dropping the newest would keep the display live while
 * silently losing the words just spoken, which is the wrong trade for a
 * transcription tool whose stated goal is to keep every word.
 */
#define _POSIX_C_SOURCE 200809L

#include "pipeline.h"

#include "audio.h"
#include "capture.h"
#include "lang.h"
#include "util.h"
#include "vad.h"
#include "writer.h"

#include <math.h>
#include "threads.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "whisper.h"   /* Silero VAD lives in whisper.cpp */
#include "parakeet.h"  /* parakeet_log_set, for quiet mode */
#include "ggml.h"

/* whisper.cpp's own logging is extremely chatty (one line per 32 ms VAD
 * window). Left on, it buries the transcript and looks like the program is
 * doing nothing but spinning. Silence it unless the user asked for detail. */
static void olas_log_quiet(enum ggml_log_level level, const char *text, void *ud) {
    (void)level; (void)text; (void)ud;
}

/* Silero's fixed analysis window: 512 samples = 32 ms at 16 kHz. Feeding it
 * anything else makes it zero-pad the tail and return probabilities computed on
 * half silence. */
#define VAD_WINDOW 512

#define UTTERQ_DEPTH 8

typedef struct {
    olas_segment seg;
} utter_item;

typedef struct {
    utter_item item[UTTERQ_DEPTH];
    int head, count;
    int closed;
    uint64_t dropped;
    olas_mutex lock;
    olas_cond  cv;
} utterq;

struct pipeline {
    pipeline_cfg cfg;

    olas_capture   *cap;
    olas_audio_ring ring;
    olas_segmenter  seg;
    olas_engine    *engine;

    struct whisper_vad_context *vctx;
    int      use_silero;
    double   prob_frame_s;

    /* Silero's window is fixed at 512 samples (32 ms @ 16 kHz). Capture blocks
     * are 800 samples (50 ms), so the audio has to be rebuffered into exact
     * windows before the VAD sees it. Feeding it partial blocks zero-pads the
     * tail and yields probabilities computed on half-silence. */
    float   *vad_buf;      /* holds up to one window */
    size_t   vad_len;
    /* Audio held back until the VAD has consumed it, so the segmenter always
     * receives audio and probabilities that describe the same span. */
    int16_t *pend;         /* pending int16 audio */
    size_t   pend_len;
    size_t   pend_cap;

    utterq   q;
    olas_thread worker;
    int      worker_started;
    volatile int local_stop;
    volatile int running;

    pipeline_stats stats;

    int16_t *block;
    float   *fblock;
    float    eprobs[128];
    float    neutral[1];
    int      vad_failed;
    size_t   chunk;
};

/* ------------------------------------------------------------------ queue -- */

static void utterq_init(utterq *q) {
    memset(q, 0, sizeof *q);
    olas_mutex_init(&q->lock);
    olas_cond_init(&q->cv);
}

static void utterq_push(utterq *q, const olas_segment *s) {
    olas_mutex_lock(&q->lock);
    if (q->count == UTTERQ_DEPTH) {
        olas_segment_free(&q->item[q->head].seg);
        q->head = (q->head + 1) % UTTERQ_DEPTH;
        --q->count;
        ++q->dropped;
    }
    const int idx = (q->head + q->count) % UTTERQ_DEPTH;
    q->item[idx].seg = *s;
    ++q->count;
    olas_cond_signal(&q->cv);
    olas_mutex_unlock(&q->lock);
}

static int utterq_pop(utterq *q, olas_segment *out) {
    olas_mutex_lock(&q->lock);
    while (q->count == 0 && !q->closed)
        olas_cond_wait(&q->cv, &q->lock);
    if (q->count == 0) {
        olas_mutex_unlock(&q->lock);
        return 0;
    }
    *out = q->item[q->head].seg;
    q->head = (q->head + 1) % UTTERQ_DEPTH;
    --q->count;
    olas_mutex_unlock(&q->lock);
    return 1;
}

static void utterq_close(utterq *q) {
    olas_mutex_lock(&q->lock);
    q->closed = 1;
    olas_cond_broadcast(&q->cv);
    olas_mutex_unlock(&q->lock);
}

/* --------------------------------------------------------------- decoder -- */

/* Per-segment streaming into the sink. This is what lets a line appear while
 * the utterance is still being decoded rather than after it finishes. */
typedef struct {
    const olas_sink *sink;
    const olas_config *cfg;
} stream_ctx;

static void stream_partial(void *ud, const char *text) {
    stream_ctx *sc = ud;
    if (!sc || !sc->sink || !sc->sink->on_partial || !text || !*text) return;
    /* The language is not known until the utterance is complete, so partials go
     * out untagged; the final line carries the tag. */
    sc->sink->on_partial(sc->sink->ctx, "", text);
}

static void decode_worker(void *arg) {
    pipeline *p = arg;
    char err[512];
    olas_segment seg;

    while (utterq_pop(&p->q, &seg)) {
        olas_result res;
        err[0] = '\0';

        stream_ctx sc;
        sc.sink = &p->cfg.sink;
        sc.cfg  = p->cfg.cfg;
        const int want_partials = p->cfg.cfg->show_partials &&
                                  p->cfg.sink.on_partial != NULL;

        if (olas_engine_run(p->engine, p->cfg.ops, seg.pcm, seg.n, &res,
                           err, sizeof err,
                           want_partials ? stream_partial : NULL,
                           want_partials ? &sc : NULL) != 0) {
            ++p->stats.errors;
            if (p->cfg.sink.on_status) {
                char m[600];
                snprintf(m, sizeof m, "decode failed (%.1fs audio): %s",
                         (double)seg.n / OLAS_SAMPLE_RATE, err);
                p->cfg.sink.on_status(p->cfg.sink.ctx, m);
            }
            olas_segment_free(&seg);
            continue;
        }

        if (p->cfg.sink.on_latency)
            p->cfg.sink.on_latency(p->cfg.sink.ctx, (int64_t)res.decode_ms,
                                   res.audio_s,
                                   res.audio_s > 0
                                       ? res.decode_ms / 1000.0 / res.audio_s : 0.0);

        if (res.text && *res.text && olas_writer_is_meaningful(res.text)) {
            /* Filter here, not in the engine. An untagged line is shown: a
             * detector that declines must never hide words the user asked for. */
            const int show =
                (!p->cfg.cfg->lang_filter[0] || !res.language[0] ||
                 olas_lang_equals(res.language, p->cfg.cfg->lang_filter));
            if (show) {
                if (p->cfg.sink.on_line)
                    p->cfg.sink.on_line(p->cfg.sink.ctx, res.language, res.text);
                ++p->stats.lines;
            }
        }
        olas_segment_free(&seg);
    }
}

/* ---------------------------------------------------------------- public -- */

static int stopped(pipeline *p) {
    if (p->local_stop) return 1;
    if (p->cfg.stop && *p->cfg.stop) return 1;
    return 0;
}

int pipeline_create(pipeline **out, const pipeline_cfg *cfg, char *err, size_t err_sz) {
    if (!out || !cfg) return -1;
    *out = NULL;

    /* Quiet the backend before anything loads, so model-load chatter does not
     * appear ahead of the first transcript line. */
    if (!cfg->verbose) {
        /* Both engines keep their own log callback; set all three so neither
         * model-load nor per-window chatter reaches the terminal. */
        whisper_log_set(olas_log_quiet, NULL);
        parakeet_log_set(olas_log_quiet, NULL);
        ggml_log_set(olas_log_quiet, NULL);
    }

    pipeline *p = calloc(1, sizeof *p);
    if (!p) { if (err) olas_strlcpy(err, "out of memory", err_sz); return -1; }
    p->cfg = *cfg;
    utterq_init(&p->q);

    /* --- engine --- */
    if (olas_engine_open(&p->engine, cfg->ops, cfg->ecfg, err, err_sz) != 0) {
        utterq_close(&p->q);
        free(p);
        return -1;
    }

    /* --- segmenter --- */
    if (olas_segmenter_init(&p->seg, cfg->cfg) != 0) {
        if (err) olas_strlcpy(err, "cannot init segmenter", err_sz);
        olas_engine_close(p->engine, cfg->ops);
        free(p);
        return -1;
    }

    /* --- capture --- */
    olas_capture_cfg ccfg;
    ccfg.device      = cfg->device;
    ccfg.sample_rate = OLAS_SAMPLE_RATE;
    ccfg.chunk_ms    = cfg->chunk_ms > 0 ? cfg->chunk_ms : 50;

    p->cap = olas_capture_open(&ccfg, err, err_sz);
    if (!p->cap) {
        olas_segmenter_free(&p->seg);
        olas_engine_close(p->engine, cfg->ops);
        free(p);
        return -1;
    }

    p->chunk = olas_capture_chunk_samples(p->cap);
    if (p->chunk == 0) {
        if (err) olas_strlcpy(err, "capture reports a zero-length chunk", err_sz);
        olas_capture_close(p->cap);
        olas_segmenter_free(&p->seg);
        olas_engine_close(p->engine, cfg->ops);
        free(p);
        return -1;
    }

    /* --- ring: 20 s of history, which is the pre-roll depth --- */
    if (olas_ring_init(&p->ring, (size_t)OLAS_SAMPLE_RATE * 20) != 0) {
        if (err) olas_strlcpy(err, "cannot allocate the audio ring", err_sz);
        olas_capture_close(p->cap);
        olas_segmenter_free(&p->seg);
        olas_engine_close(p->engine, cfg->ops);
        free(p);
        return -1;
    }

    p->block   = malloc(p->chunk * sizeof(int16_t));
    p->fblock  = malloc(p->chunk * sizeof(float));
    p->vad_buf = malloc((size_t)VAD_WINDOW * sizeof(float));
    p->pend_cap = p->chunk * 4;
    p->pend    = malloc(p->pend_cap * sizeof(int16_t));
    if (!p->block || !p->fblock) {
        if (err) olas_strlcpy(err, "out of memory", err_sz);
        free(p->block); free(p->fblock);
        olas_ring_free(&p->ring);
        olas_capture_close(p->cap);
        olas_segmenter_free(&p->seg);
        olas_engine_close(p->engine, cfg->ops);
        free(p);
        return -1;
    }

    /* --- Silero VAD, optional ---
     *
     * TWO switches, both must allow it:
     *   cfg->cfg->vad_enabled  the user's choice (Options menu / olas2.conf)
     *   cfg->vad_model != "-"  a model path was supplied
     *
     * vad_enabled defaults to 0, so a fresh install runs on the energy gate and
     * the model file is never opened. Setting it to 1 in the menu (or the conf)
     * opts into Silero. The decision is made HERE, once, at build time - which
     * is why changing it needs a restart rather than a live reconfigure. */
    p->prob_frame_s = 0.032;
    const int vad_wanted = (!cfg->cfg || cfg->cfg->vad_enabled) &&
                           cfg->vad_model && strcmp(cfg->vad_model, "-") != 0;
    if (vad_wanted) {
        FILE *f = fopen(cfg->vad_model, "rb");
        if (f) {
            fclose(f);
            struct whisper_vad_context_params vp = whisper_vad_default_context_params();
            vp.n_threads = 1;
            vp.use_gpu = false;
            p->vctx = whisper_vad_init_from_file_with_params(cfg->vad_model, vp);
            if (p->vctx) p->use_silero = 1;
        }
    }

    *out = p;
    return 0;
}

void pipeline_set_sink(pipeline *p, const olas_sink *sink) {
    if (!p || !sink) return;
    p->cfg.sink = *sink;
}

void pipeline_stop(pipeline *p) {
    if (!p) return;
    p->local_stop = 1;
}

int pipeline_run(pipeline *p, char *err, size_t err_sz) {
    if (!p) return -1;
    if (err && err_sz) err[0] = '\0';

    p->local_stop = 0;
    p->running = 1;

    if (olas_thread_create(&p->worker, decode_worker, p) != 0) {
        if (err) olas_strlcpy(err, "cannot start the decode thread", err_sz);
        p->running = 0;
        return -1;
    }
    p->worker_started = 1;

    int rc = 0;

    while (!stopped(p)) {
        err[0] = '\0';
        const int r = olas_capture_read(p->cap, p->block, p->chunk, err, err_sz);
        if (r == -2) break;                 /* EOF or interrupted: normal stop */
        if (r != 0) { rc = -1; break; }

        olas_ring_append(&p->ring, p->block, p->chunk);

        /* Queue the audio; it is consumed below in VAD-window-sized steps so
         * the segmenter receives audio and probabilities covering the same
         * span. */
        if (p->pend_len + p->chunk > p->pend_cap) {
            p->pend_cap = (p->pend_len + p->chunk) * 2;
            int16_t *np = realloc(p->pend, p->pend_cap * sizeof(int16_t));
            if (!np) break;
            p->pend = np;
        }
        memcpy(p->pend + p->pend_len, p->block, p->chunk * sizeof(int16_t));
        p->pend_len += p->chunk;

        /* Silero needs exactly 512 samples per call. The energy gate can use
         * whichever block size is convenient, so it consumes everything. */
        /* Both paths use a fixed window. With the energy gate, sizing the
         * window to the whole pending buffer meant the backlog was rescanned
         * from scratch on every block. */
        const size_t vad_win = (size_t)VAD_WINDOW;

        size_t off = 0;
        while (p->pend_len - off >= vad_win) {
            const int16_t *chunk_ptr = p->pend + off;
            const size_t chunk_n = vad_win;

            int n_frames = 0;
            const float *probs = NULL;

            if (p->use_silero) {
                olas_i16_to_f32(chunk_ptr, p->vad_buf, chunk_n);
                if (!whisper_vad_detect_speech_no_reset(p->vctx, p->vad_buf,
                                                        (int)chunk_n)) {
                    /* The VAD failed on this window. Do NOT drop the audio:
                     * the segmenter still needs it, and silently discarding
                     * samples here means words go missing with no trace.
                     * Report it once and fall through with a neutral
                     * probability so the segmenter keeps its timeline. */
                    if (!p->vad_failed) {
                        p->vad_failed = 1;
                        if (p->cfg.sink.on_status)
                            p->cfg.sink.on_status(p->cfg.sink.ctx,
                                                  "vad failed on a window; "
                                                  "continuing without a decision");
                    }
                    n_frames = 1;
                    p->neutral[0] = 0.0f;
                    probs = p->neutral;
                } else {
                    n_frames = whisper_vad_n_probs(p->vctx);
                    probs = whisper_vad_probs(p->vctx);
                }
                /* One probability per 512-sample window. This is a property of
                 * the model, not something to derive from the block size. */
                p->prob_frame_s = (double)VAD_WINDOW / (double)OLAS_SAMPLE_RATE;
            } else {
                /* Energy gate. The frame size must divide the window exactly,
                 * or the tail samples are never scored: a 512-sample window
                 * with 20 ms (320-sample) frames yields ONE frame covering 320
                 * samples and 192 samples vanish. The segmenter then advances
                 * by a different amount than the audio it is handed and the
                 * timeline drifts until no speech is ever accumulated.
                 *
                 * So derive the frame length from the window instead of
                 * hardcoding 20 ms: 512 / 64 = 8 samples would be absurd, so
                 * pick the largest divisor of the window that is at least
                 * ~10 ms, and report that as the frame duration. */
                size_t fsz = (size_t)(OLAS_SAMPLE_RATE / 100);   /* ~10 ms */
                if (fsz == 0) fsz = 1;
                while (fsz > 1 && (chunk_n % fsz) != 0) --fsz;
                n_frames = (int)(chunk_n / fsz);
                if (n_frames > (int)(sizeof p->eprobs / sizeof p->eprobs[0]))
                    n_frames = (int)(sizeof p->eprobs / sizeof p->eprobs[0]);
                for (int i = 0; i < n_frames; ++i) {
                    const double rms = olas_rms_i16(chunk_ptr + (size_t)i * fsz, fsz);
                    /* Map RMS to a speech probability across the range real
                     * speech actually occupies.
                     *
                     * The previous formula was (rms/100)*0.5, which saturates
                     * at 1.0 from rms 200 upward. Real speech sits around
                     * 300-12000, so EVERY window scored 1.0: the gate never
                     * saw silence, no segment could ever close on a pause, and
                     * the fallback path produced no output at all.
                     *
                     * A log map over 100..2000 keeps quiet speech above the
                     * threshold and gives the trailing pause a chance to fall
                     * below it. */
                    const double lo = 100.0, hi = 2000.0;
                    double pr;
                    if (rms <= lo) pr = 0.0;
                    else if (rms >= hi) pr = 1.0;
                    else pr = (log(rms) - log(lo)) / (log(hi) - log(lo));
                    p->eprobs[i] = (float)pr;
                }
                probs = p->eprobs;
                p->prob_frame_s = (double)fsz / (double)OLAS_SAMPLE_RATE;
            }

            olas_segment out;
            memset(&out, 0, sizeof out);
            const olas_seg_status st = olas_segmenter_feed(&p->seg, &p->ring,
                                                          chunk_ptr, chunk_n,
                                                          probs, n_frames,
                                                          p->prob_frame_s, &out);
            if (st != OLAS_SEG_NONE) {
                const size_t min_n = (size_t)(OLAS_SAMPLE_RATE * 80 / 1000);
                if (out.n >= min_n) utterq_push(&p->q, &out);
                else olas_segment_free(&out);
            }

            off += chunk_n;
        }

        /* Keep the remainder for the next capture block. */
        if (off > 0) {
            memmove(p->pend, p->pend + off, (p->pend_len - off) * sizeof(int16_t));
            p->pend_len -= off;
        }

        p->stats.ring_dropped_samples = p->ring.dropped_samples;
    }

    utterq_close(&p->q);
    if (p->worker_started) {
        olas_thread_join(&p->worker);
        p->worker_started = 0;
    }

    p->stats.dropped_utterances = p->q.dropped;
    p->running = 0;
    if (err && err_sz && rc != 0 && !err[0])
        olas_strlcpy(err, "capture stopped unexpectedly", err_sz);
    return rc;
}

const char *pipeline_capture_source(const pipeline *p) {
    if (!p || !p->cap) return "";
    return olas_capture_source_name(p->cap);
}

int pipeline_capture_is_input(const pipeline *p) {
    if (!p || !p->cap) return 0;
    return olas_capture_is_input(p->cap);
}

int pipeline_is_running(const pipeline *p) { return p ? p->running : 0; }

void pipeline_get_stats(const pipeline *p, pipeline_stats *out) {
    if (!p || !out) return;
    *out = p->stats;
}

void pipeline_destroy(pipeline *p) {
    if (!p) return;
    utterq_close(&p->q);
    if (p->worker_started) {
        olas_thread_join(&p->worker);
        p->worker_started = 0;
    }
    /* Drain anything left so its PCM is freed. */
    olas_segment seg;
    while (utterq_pop(&p->q, &seg)) olas_segment_free(&seg);

    if (p->vctx) whisper_vad_free(p->vctx);
    olas_ring_free(&p->ring);
    olas_capture_close(p->cap);
    olas_segmenter_free(&p->seg);
    if (p->engine) olas_engine_close(p->engine, p->cfg.ops);
    free(p->block);
    free(p->fblock);
    free(p->vad_buf);
    free(p->pend);
    olas_mutex_destroy(&p->q.lock);
    olas_cond_destroy(&p->q.cv);
    free(p);
}
