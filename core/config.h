/* config.h — olas2.conf, with the same tolerant parsing OLAS 1.1 had.
 *
 * Rule kept from 1.1: bad values and unknown keys warn on stderr, they never
 * stop the program starting. A transcription tool that refuses to run because
 * of a typo in a comment-heavy config file is worse than one that runs with a
 * sensible default and says so. */
#ifndef OLAS2_CONFIG_H
#define OLAS2_CONFIG_H

#include <stddef.h>

/* extern "C": keeps symbols unmangled for the Win32 C++ front end. */
#ifdef __cplusplus
extern "C" {
#endif


typedef struct olas_config {
    /* --- vad ------------------------------------------------------------ */
    double vad_threshold;            /* 0.0-1.0, speech probability        */
    int    vad_min_speech_ms;        /* 64-5000                            */
    int    vad_min_silence_ms;       /* 100-8000                           */
    double vad_max_speech_s;         /* 1-60, force a cut here (latency)   */
    int    vad_speech_pad_ms;        /* 0-1000                             */

    /* --- segmentation --------------------------------------------------- */
    /* How much audio to keep before the detected speech start, so the first
     * phoneme is not clipped. This is the single most common cause of a
     * dropped first word in chunked ASR. */
    int    preroll_ms;

    /* --- output --------------------------------------------------------- */
    int    show_timestamps;          /* [HH:MM:SS]                         */
    int    show_lang_tag;            /* [spa] / [eng]                      */
    int    timestamp_style;          /* 0 = wall clock, 1 = audio offset   */
    char   lang_filter[64];          /* "" = everything; "es" = only es    */
    int    show_partials;            /* print in-progress text             */

    /* --- display -------------------------------------------------------- */
    int    font_pt;                  /* transcript text size               */
    int    wrap_width;               /* 0 = window width                   */
    int    auto_scroll;
    int    digits_as_numerals;      /* 'six nine two' -> '692'            */
    int    dark_theme;               /* 1 = dark, the default */
    int    capture_input;            /* 0 = system output (default), 1 = mic */

    /* --- engine --------------------------------------------------------- */
    int    threads;                  /* 0 = from plan/mode                 */
    int    mode;                     /* olas_mode; default normal          */
    int    vad_enabled;              /* 0 = plain energy gate (DEFAULT),
                                      * 1 = Silero VAD. Exposed in the Options
                                      * menu; needs a restart because the
                                      * detector is chosen at pipeline build.
                                      * Default is off so lines flow
                                      * continuously out of the box; Silero is
                                      * opt-in for speech-over-music. */
    int    vad_min_silence_user_set; /* 1 = the config file pinned it      */
    int    vad_max_speech_user_set;  /* 1 = the config file pinned it      */
    int    affinity_cores;           /* -1 = from plan, 0 = off            */
    char   engine[16];               /* "parakeet" | "whisper"             */
    int    no_context;               /* do not condition on previous text  */

    /* --- updates -------------------------------------------------------- */
    /* The release tag the user said "don't remind me" about, e.g. "v2.1.0".
     * Empty means never dismissed.
     *
     * Keyed on the TAG, not a boolean, on purpose: a plain "don't check" flag
     * would silently disable update checks for every future release too. With
     * the tag, dismissing 2.1 still lets 2.2 prompt. */
    char   update_dismissed_tag[64];
} olas_config;

void olas_config_defaults(olas_config *c);

/* Load path into c. Missing file is not an error (returns 0, defaults kept).
 * Returns the number of keys applied, or -1 if the file existed but could not
 * be opened. Bad individual values warn and are skipped. */
int olas_config_load(olas_config *c, const char *path);

/* Write a commented template to path. */
int olas_config_write_template(const char *path);


#ifdef __cplusplus
}
#endif
#endif /* OLAS2_CONFIG_H */
