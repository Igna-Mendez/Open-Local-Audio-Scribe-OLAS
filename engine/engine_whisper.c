/* engine_whisper.c — Whisper backend, kept as the long-tail fallback.
 *
 * Parakeet v3 covers 25 European languages. Whisper covers 99. Users outside
 * that set (Japanese, Mandarin, Korean, Arabic...) would otherwise get silence,
 * so this backend exists. It is not the default: it is 2.5x the parameters and
 * roughly 20x the throughput cost for the languages Parakeet does handle.
 *
 * It also fixes the three defects found in whisperpipe.c, because those bugs
 * are in the code that this file replaces:
 *
 *   1. whisperpipe trimmed the VAD window and then set `audio_ctx` from the
 *      trimmed length WITHOUT telling whisper where the window started, so it
 *      encoded the wrong 30 s of mel. Here the whole utterance is segmented by
 *      the VAD upstream and passed whole, so there is no trim to get wrong and
 *      audio_ctx is left at the model default.
 *   2. `best_of = 1` together with `temperature_inc = 0.4` contradicted itself.
 *      Here fallback is configured coherently: greedy, best_of 5, temperature
 *      increment 0.2, which is whisper's own recommended fallback ladder.
 *   3. The upstream audio buffer race does not exist here because the VAD
 *      hands over an owned copy.
 */
#define _POSIX_C_SOURCE 200809L

#include "engine.h"
#include "audio.h"
#include "lang.h"
#include "util.h"
#include "writer.h"

#include <stdlib.h>
#include <string.h>

#include "whisper.h"

struct olas_engine {
    struct whisper_context *ctx;
    float *f32;
    size_t f32_cap;
    char language[16];        /* "" = auto */
    int no_context;
    int verbose;
};

static void set_err(char *err, size_t n, const char *msg) {
    if (err && n) olas_strlcpy(err, msg ? msg : "unknown error", n);
}

static int wh_init(olas_engine **out, const olas_engine_cfg *cfg,
                   char *err, size_t err_sz) {
    if (!out || !cfg || !cfg->model_path) { set_err(err, err_sz, "no model path"); return -1; }

    olas_engine *e = calloc(1, sizeof *e);
    if (!e) { set_err(err, err_sz, "out of memory"); return -1; }

    /* CPU only, same reasoning as the Parakeet backend. flash_attn stays off:
     * it is an accelerated-backend optimisation and is slower on CPU. */
    struct whisper_context_params cp = whisper_context_default_params();
    cp.use_gpu    = false;
    cp.gpu_device = 0;
    cp.flash_attn = false;

    e->ctx = whisper_init_from_file_with_params(cfg->model_path, cp);
    if (!e->ctx) {
        char msg[512];
        snprintf(msg, sizeof msg, "could not load Whisper model: %s", cfg->model_path);
        set_err(err, err_sz, msg);
        free(e);
        return -1;
    }

    if (cfg->language && *cfg->language && !olas_str_ieq(cfg->language, "auto"))
        olas_strlcpy(e->language, cfg->language, sizeof e->language);
    else
        e->language[0] = '\0';

    e->no_context = cfg->no_context;
    e->verbose    = cfg->verbose;
    *out = e;
    return 0;
}

static void wh_destroy(olas_engine *e) {
    if (!e) return;
    if (e->ctx) whisper_free(e->ctx);
    free(e->f32);
    free(e);
}

static int wh_transcribe(olas_engine *e, const int16_t *pcm, size_t n,
                         olas_result *res, char *err, size_t err_sz,
                         void (*on_partial)(void *ud, const char *text),
                         void *ud) {
    /* Whisper decodes the whole window before returning, so there is nothing to
     * stream. The callback is accepted and ignored. */
    (void)on_partial; (void)ud;
    if (!e || !e->ctx || !pcm || !res) { set_err(err, err_sz, "bad args"); return -1; }
    res->language[0] = '\0';
    res->text = "";
    res->decode_ms = 0;
    res->audio_s = 0;
    if (n == 0) return 0;

    if (e->f32_cap < n) {
        float *p = realloc(e->f32, n * sizeof(float));
        if (!p) { set_err(err, err_sz, "out of memory"); return -1; }
        e->f32 = p;
        e->f32_cap = n;
    }
    olas_i16_to_f32(pcm, e->f32, n);

    struct whisper_full_params p = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
    p.language         = e->language[0] ? e->language : "auto";
    p.translate        = false;
    p.no_context       = e->no_context ? true : false;
    p.single_segment   = false;
    p.print_progress   = false;
    p.print_special    = false;
    p.print_realtime   = false;
    p.print_timestamps = false;
    p.suppress_blank   = true;
    p.suppress_nst     = true;
    p.greedy.best_of   = 5;
    p.temperature_inc  = 0.2f;
    /* audio_ctx left at the model default (0): the utterance is already
     * exactly the span we want encoded, so there is nothing to trim. */
    p.audio_ctx        = 0;

    const double t0 = olas_now_s();
    const int rc = whisper_full(e->ctx, p, e->f32, (int)n);
    const double t1 = olas_now_s();
    if (rc != 0) {
        char msg[128];
        snprintf(msg, sizeof msg, "whisper_full failed (%d)", rc);
        set_err(err, err_sz, msg);
        return -1;
    }

    static char joined[8192];
    joined[0] = '\0';
    const int nseg = whisper_full_n_segments(e->ctx);
    for (int i = 0; i < nseg; ++i) {
        const char *t = whisper_full_get_segment_text(e->ctx, i);
        if (!t || !*t) continue;
        if (joined[0]) olas_strlcpy(joined + strlen(joined), " ",
                                    sizeof joined - strlen(joined));
        olas_strlcpy(joined + strlen(joined), t, sizeof joined - strlen(joined));
    }

    char norm[8192];
    olas_writer_normalize(joined, norm, sizeof norm);
    static char out_text[8192];
    olas_strlcpy(out_text, norm, sizeof out_text);

    const int lid = whisper_full_lang_id(e->ctx);
    const char *lang = lid >= 0 ? whisper_lang_str(lid) : "";
    char canon[8] = {0};
    if (lang && *lang) (void)olas_lang_canon(lang, canon);

    res->text      = out_text;
    res->decode_ms = (t1 - t0) * 1000.0;
    res->audio_s   = (double)n / (double)OLAS_SAMPLE_RATE;
    olas_strlcpy(res->language, canon, sizeof res->language);

    if (e->verbose)
        fprintf(stderr, "olas2: whisper decode %.0f ms for %.2f s (rtf %.2f) lang=%s\n",
                res->decode_ms, res->audio_s,
                res->audio_s > 0 ? res->decode_ms / 1000.0 / res->audio_s : 0.0,
                canon[0] ? canon : "?");
    return 0;
}

static const char *wh_languages(void) { return "99 languages (see whisper docs)"; }

static int wh_supports(const char *code) {
    char canon[8];
    if (olas_lang_canon(code, canon) != 0) return 0;
    return whisper_lang_id(canon) >= 0 || whisper_lang_id(code) >= 0;
}

const olas_engine_ops olas_engine_ops_whisper = {
    "whisper",
    "whisper.cpp",
    wh_init,
    wh_transcribe,
    wh_destroy,
    wh_languages,
    wh_supports,
};
