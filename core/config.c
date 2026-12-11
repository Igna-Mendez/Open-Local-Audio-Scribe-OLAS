#define _POSIX_C_SOURCE 200809L

#include "config.h"
#include "plan.h"
#include "lang.h"
#include "util.h"

#include <stdio.h>
#include <string.h>

void olas_config_defaults(olas_config *c) {
    if (!c) return;
    memset(c, 0, sizeof *c);

    /* VAD gate OFF by default (option B). The Silero detector improves
     * accuracy on speech-over-music, but it also holds a line back until it
     * sees a pause, which is what makes output feel chunky. Shipping it off
     * keeps the transcript flowing; turning it on in Options trades some
     * immediacy for better segmentation. Switching needs a restart: the
     * detector is chosen once, when the pipeline is built. */
    c->vad_enabled        = 0;
    c->vad_threshold      = 0.5;
    c->vad_min_speech_ms  = 80;
    c->vad_min_silence_ms = 500;
    c->vad_max_speech_s   = 5.0;   /* latency cap: never wait longer than this */
    c->vad_speech_pad_ms  = 100;

    /* 300 ms of pre-roll: matched to OLAS 1.1's VAD_PREROLL_MS, which was
     * tuned on real speech to stop the first word being clipped. */
    c->preroll_ms         = 300;

    c->show_timestamps    = 0;   /* off by default: less chrome, more text */
    c->show_lang_tag      = 1;
    c->timestamp_style    = 0;
    c->lang_filter[0]     = '\0';
    c->show_partials      = 1;

    c->font_pt            = 13;
    c->wrap_width         = 0;
    c->auto_scroll        = 1;
    c->digits_as_numerals = 1;
    c->dark_theme         = 1;   /* dark by default */
    c->capture_input      = 0;   /* system output by default */

    c->threads            = 0;
    c->mode               = OLAS_MODE_NORMAL;
    c->vad_min_silence_user_set = 0;
    c->vad_max_speech_user_set = 0;
    c->affinity_cores     = -1;
    olas_strlcpy(c->engine, "parakeet", sizeof c->engine);
    c->no_context         = 1;   /* every utterance independent by default */
    c->update_dismissed_tag[0] = '\0';  /* nothing dismissed yet          */
}

/* Assign helpers. Each validates its range and warns on rejection, which is
 * what stops "vad_threshold = 50" from silently meaning 50.0. */
#define WARN(key, why) \
    do { fprintf(stderr, "olas2: %s:%d: %s: %s (ignored)\n", path, lineno, (key), (why)); } while (0)

static void set_double(olas_config *c, const char *path, int lineno, const char *key,
                       const char *val, double *dst, double lo, double hi) {
    double d;
    if (olas_parse_double(val, &d) != 0) { WARN(key, "not a number"); return; }
    if (d < lo || d > hi)                { WARN(key, "out of range"); return; }
    *dst = d;
}

static void set_int(olas_config *c, const char *path, int lineno, const char *key,
                    const char *val, int *dst, int lo, int hi) {
    int i;
    if (olas_parse_int(val, &i) != 0) { WARN(key, "not an integer"); return; }
    if (i < lo || i > hi)             { WARN(key, "out of range"); return; }
    *dst = i;
}

static void set_bool(olas_config *c, const char *path, int lineno, const char *key,
                     const char *val, int *dst) {
    int b;
    if (olas_parse_bool(val, &b) != 0) { WARN(key, "expected yes/no/true/false/1/0"); return; }
    *dst = b;
}

int olas_config_load(olas_config *c, const char *path) {
    if (!c || !path) return -1;
    FILE *f = fopen(path, "r");
    if (!f) return 0;   /* absent is fine: defaults already applied */

    char line[512];
    int lineno = 0, applied = 0;

    while (fgets(line, sizeof line, f)) {
        ++lineno;
        char *s = olas_trim(line);
        if (!*s || *s == '#' || *s == ';' || *s == '[') continue;

        char *eq = strchr(s, '=');
        if (!eq) {
            fprintf(stderr, "olas2: %s:%d: no '=' in line (ignored)\n", path, lineno);
            continue;
        }
        *eq = '\0';
        char *key = olas_trim(s);
        char *val = olas_trim(eq + 1);

        /* Strip an inline comment. Only '#' is honoured: ';' is a legal
         * character in a language filter value. */
        char *hash = strstr(val, "#");
        if (hash) { *hash = '\0'; val = olas_trim(val); }

        if      (!strcmp(key, "vad_threshold"))          set_double(c, path, lineno, key, val, &c->vad_threshold, 0.0, 1.0);
        else if (!strcmp(key, "vad_enabled"))           set_bool(c, path, lineno, key, val, &c->vad_enabled);
        else if (!strcmp(key, "vad_min_speech_ms"))      set_int(c, path, lineno, key, val, &c->vad_min_speech_ms, 64, 5000);
        else if (!strcmp(key, "vad_min_silence_ms")) {
            set_int(c, path, lineno, key, val, &c->vad_min_silence_ms, 100, 8000);
            /* Remembered so the performance mode does not overwrite an explicit
             * choice: a value in the file always wins over the mode default. */
            c->vad_min_silence_user_set = 1;
        }
        else if (!strcmp(key, "vad_max_speech_s")) {
            set_double(c, path, lineno, key, val, &c->vad_max_speech_s, 1.0, 60.0);
            c->vad_max_speech_user_set = 1;
        }
        else if (!strcmp(key, "vad_speech_pad_ms"))      set_int(c, path, lineno, key, val, &c->vad_speech_pad_ms, 0, 1000);
        else if (!strcmp(key, "preroll_ms"))             set_int(c, path, lineno, key, val, &c->preroll_ms, 0, 2000);
        else if (!strcmp(key, "show_timestamps"))        set_bool(c, path, lineno, key, val, &c->show_timestamps);
        else if (!strcmp(key, "show_lang_tag"))          set_bool(c, path, lineno, key, val, &c->show_lang_tag);
        else if (!strcmp(key, "timestamp_style")) {
            int v;
            if (olas_parse_int(val, &v) == 0 && v >= 0 && v <= 1) c->timestamp_style = v;
            else WARN(key, "expected 0 (wall clock) or 1 (audio offset)");
        }
        else if (!strcmp(key, "lang_filter")) {
            char canon[OLAS_LANG_CODE_MAX];
            if (!strcmp(val, "") || !strcmp(val, "all") || !strcmp(val, "auto")) {
                c->lang_filter[0] = '\0';
            } else {
                (void)olas_lang_canon(val, canon);
                olas_strlcpy(c->lang_filter, canon, sizeof c->lang_filter);
            }
        }
        else if (!strcmp(key, "show_partials"))          set_bool(c, path, lineno, key, val, &c->show_partials);
        else if (!strcmp(key, "font_pt"))                set_int(c, path, lineno, key, val, &c->font_pt, 6, 48);
        else if (!strcmp(key, "wrap_width"))             set_int(c, path, lineno, key, val, &c->wrap_width, 0, 400);
        else if (!strcmp(key, "auto_scroll"))            set_bool(c, path, lineno, key, val, &c->auto_scroll);
        else if (!strcmp(key, "dark_theme"))             set_bool(c, path, lineno, key, val, &c->dark_theme);
        else if (!strcmp(key, "digits_as_numerals"))     set_bool(c, path, lineno, key, val, &c->digits_as_numerals);
        else if (!strcmp(key, "capture_input"))          set_bool(c, path, lineno, key, val, &c->capture_input);
        else if (!strcmp(key, "threads"))                set_int(c, path, lineno, key, val, &c->threads, 0, 256);
        else if (!strcmp(key, "mode")) {
            c->mode = olas_mode_from_str(val, c->mode);
            if ((int)c->mode < 0) c->mode = OLAS_MODE_NORMAL;
        }
        else if (!strcmp(key, "affinity_cores"))         set_int(c, path, lineno, key, val, &c->affinity_cores, 0, 256);
        else if (!strcmp(key, "engine")) {
            if (olas_str_ieq(val, "parakeet") || olas_str_ieq(val, "whisper"))
                olas_strlcpy(c->engine, val, sizeof c->engine);
            else WARN(key, "expected parakeet or whisper");
        }
        else if (!strcmp(key, "no_context"))             set_bool(c, path, lineno, key, val, &c->no_context);
        else if (!strcmp(key, "update_dismissed_tag"))
            olas_strlcpy(c->update_dismissed_tag, val, sizeof c->update_dismissed_tag);
        else {
            fprintf(stderr, "olas2: %s:%d: unknown key '%s' (ignored)\n", path, lineno, key);
            continue;
        }
        ++applied;
    }
    fclose(f);
    return applied;
}

int olas_config_write_template(const char *path) {
    FILE *f = fopen(path, "w");
    if (!f) return -1;
    fputs(
"# olas2.conf — Olas2 runtime configuration\n"
"#\n"
"# Every key is optional. Delete this file and built-in defaults apply.\n"
"# Bad values warn on stderr and are skipped; they never stop the program.\n"
"#\n"
"# Thread count and affinity are decided by the probe, not here. Use\n"
"# 'olas2 --diagnose' to see what it chose, and --threads / --cores to\n"
"# override. Olas2 is CPU-only by design (see src/core/plan.h).\n"
"\n"
"[general]\n"
"\n"
"# ---- voice activity detection ------------------------------------------\n"
"# Speech probability threshold. Higher = stricter, shorter chunks.\n"
"vad_threshold = 0.5\n"
"\n"
"# Shortest burst that counts as speech, and shortest gap that ends it.\n"
"# 500 ms of silence keeps a sentence with a pause in it as one line, which\n"
"# is what makes the transcript readable rather than confetti.\n"
"vad_enabled = no\n"
"  # no = energy gate (default, flows continuously)\n"
"  # yes = Silero VAD (better on speech-over-music, needs a restart)\n"
"vad_min_speech_ms = 250\n"
"vad_min_silence_ms = 500\n"
"\n"
"# Hard cap on one segment. Longer speech is cut and continues on a new line.\n"
"vad_max_speech_s = 5\n"
"\n"
"# Audio kept either side of detected speech.\n"
"vad_speech_pad_ms = 100\n"
"\n"
"# Audio kept BEFORE the detected speech start. Without this the first\n"
"# phoneme of every utterance is clipped and the first word goes missing —\n"
"# the single most common chunked-ASR defect. 300 ms matches OLAS 1.1.\n"
"preroll_ms = 300\n"
"\n"
"# ---- output ------------------------------------------------------------\n"
"# [HH:MM:SS] before each line\n"
"show_timestamps = no\n"
"\n"
"# [spa] / [eng] tag before each line (ISO 639-2/B)\n"
"show_lang_tag = yes\n"
"\n"
"# 0 = wall-clock time of transcription, 1 = offset into the session\n"
"timestamp_style = 0\n"
"\n"
"# Only print segments in this language: 'es', 'en', or empty for all.\n"
"lang_filter =\n"
"\n"
"# Print text while it is still being decoded (updates in place).\n"
"show_partials = yes\n"
"\n"
"# ---- display -----------------------------------------------------------\n"
"font_pt = 13\n"
"\n"
"# 0 = wrap to window width, otherwise a fixed column count\n"
"wrap_width = 0\n"
"auto_scroll = yes\n"
"\n# Performance mode: potato (2 threads) | normal (4 threads) | max (all\n"
"# physical cores). Threads are always capped at the physical core count:\n"
"# measured 2.7x SLOWER at 12 threads than 8 on a 6-core/12-thread CPU.\n"
"mode = normal\n"
"\n# Rewrite runs of spoken digits as numerals: \"six nine two\" -> \"692\".\n"
"# Only runs of two or more single digits are touched, so ordinary words\n"
"# like \"one thing\" are left alone.\n"
"digits_as_numerals = yes\n"
"\ndark_theme = yes\n"
"# 0 = system output (what the machine plays), 1 = microphone\n"
"capture_input = 0\n"
"\n"
"# ---- engine ------------------------------------------------------------\n"
"# parakeet: 25 European languages, one model, auto-detect (recommended)\n"
"# whisper : 99 languages, larger and slower; kept as the long-tail fallback\n"
"engine = parakeet\n"
"\n"
"# Do not use earlier text as a prompt for the next segment.\n"
"no_context = yes\n"
"\n"
"# Uncomment to override the probe. -1 means \"decide from hardware\".\n"
"# threads = 0\n"
"# affinity_cores = -1\n",
        f);
    fclose(f);
    return 0;
}
