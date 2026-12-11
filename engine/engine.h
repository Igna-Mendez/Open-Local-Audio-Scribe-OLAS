/* engine.h — the one interface every ASR backend implements.
 *
 * The point of this indirection is portability of *choice*: Parakeet is the
 * default because it is 25 languages at 0.6 B params with auto-detection, and
 * Whisper is the fallback for the 74 languages Parakeet lacks. The rest of the
 * program (capture, VAD, panes, UI) never learns which one is running.
 *
 * Everything here is called from ONE worker thread. Engines are not
 * thread-safe by contract; the app guarantees single-threaded use. That is a
 * deliberate simplification over OLAS 1.1's two-worker design, which existed
 * only because it ran two monolingual models.
 */
#ifndef OLAS2_ENGINE_H
#define OLAS2_ENGINE_H

#include "plan.h"

#include <stddef.h>
#include <stdint.h>

/* extern "C": keeps symbols unmangled for the Win32 C++ front end. */
#ifdef __cplusplus
extern "C" {
#endif


typedef struct olas_engine olas_engine;

typedef struct {
    /* Model file (.bin / .gguf) */
    const char *model_path;
    /* Thread counts from the plan. Olas2 is CPU-only by design (see
     * plan.h); engines have no device to choose. */
    int  enc_threads;
    int  dec_threads;
    /* Language hint: "" or "auto" lets the engine detect. A specific code
     * forces it where the engine supports forcing, and is ignored where it
     * does not (Parakeet always auto-detects; that is the point of it). */
    const char *language;
    /* Do not condition on earlier text. */
    int  no_context;
    /* Print per-token/per-segment progress callbacks. */
    int  verbose;
    /* Rewrite spoken digit runs as numerals. */
    int  digits_as_numerals;
} olas_engine_cfg;

typedef struct {
    /* Which language this utterance was, canonical 2-letter code. Empty if the
     * engine could not tell. */
    char language[8];
    /* The decoded text, normalised. Owned by the engine, valid until the next
     * call. Do not free. */
    const char *text;
    /* Decoded duration, for latency reporting. */
    double decode_ms;
    double audio_s;
} olas_result;

typedef struct {
    const char *name;                 /* "parakeet", "whisper"           */
    const char *version;              /* backend version string          */
    int  (*init)(olas_engine **out, const olas_engine_cfg *cfg, char *err, size_t err_sz);
    /* Transcribe one utterance. Returns 0 on success, -1 on failure (err set).
     * A successful call with an empty result is legal and means "no speech". */
    /* Transcribe one utterance.
     *
     * `on_partial` (may be NULL) is called with text as each segment is
     * produced, BEFORE the call returns. That is what makes the transcript
     * appear while the speaker is still talking instead of all at once when
     * the utterance closes. The final, joined text still comes back in res. */
    int  (*transcribe)(olas_engine *e, const int16_t *pcm, size_t n,
                       olas_result *res, char *err, size_t err_sz,
                       void (*on_partial)(void *ud, const char *text), void *ud);
    void (*destroy)(olas_engine *e);
    /* Languages this engine can actually produce, as a comma list, for the
     * planner and for --list-languages. */
    const char *(*languages)(void);
    int  (*supports)(const char *lang_code);
} olas_engine_ops;

/* Backend registry. Only the compiled-in ones are returned. */
extern const olas_engine_ops olas_engine_ops_parakeet;
#if OLAS2_WITH_WHISPER
extern const olas_engine_ops olas_engine_ops_whisper;
#endif

/* Pick an engine by name ("parakeet"/"whisper"), falling back sensibly. */
const olas_engine_ops *olas_engine_pick(const char *name, const char *lang_filter,
                                       char *err, size_t err_sz);

/* Convenience wrappers that dispatch through the ops. */
int  olas_engine_open(olas_engine **e, const olas_engine_ops *ops,
                      const olas_engine_cfg *cfg, char *err, size_t err_sz);
int  olas_engine_run(olas_engine *e, const olas_engine_ops *ops,
                     const int16_t *pcm, size_t n, olas_result *res,
                     char *err, size_t err_sz,
                     void (*on_partial)(void *ud, const char *text), void *ud);
void olas_engine_close(olas_engine *e, const olas_engine_ops *ops);


#ifdef __cplusplus
}
#endif
#endif /* OLAS2_ENGINE_H */
