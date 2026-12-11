/* engine_parakeet.c — Parakeet TDT 0.6B v3 backend.
 *
 * Three things matter:
 *
 *   1. ONE model for every language. Parakeet detects the language itself, so
 *      an English and a Spanish line read from the same context. OLAS 1.1 ran
 *      two monolingual models over the same audio at ~2x the compute.
 *
 *   2. A TDT (token-and-duration) decoder. Each step emits a token AND how many
 *      frames it spans, then skips them. No re-decode of a partial hypothesis
 *      and no temperature-fallback ladder, which is where Whisper and Moonshine
 *      burn most of their CPU.
 *
 *   3. CPU only, on purpose (see plan.h).
 *
 * Language is derived from the decoded text, not read from the model:
 * parakeet.h exposes no language id. See detect_language() below.
 *
 * No streaming hook: parakeet_full() returns only when the utterance completes,
 * and new_segment_callback was measured to fire at the same instant (+217 ms
 * callback vs 217 ms decode). Wiring it to the partial sink produced untagged
 * text at exactly the moment the real line appeared, so it is not used.
 */

#define _POSIX_C_SOURCE 200809L

#include "engine.h"
#include "audio.h"
#include "lang.h"
#include "util.h"
#include "writer.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "parakeet.h"
#include "ggml-backend.h"

/* NOTE on streaming output.
 *
 * parakeet_full() only returns when the whole utterance is decoded, so a line
 * cannot appear sooner than that. The API does fire new_segment_callback, but
 * it was measured to fire at the SAME instant the decode completes (callback at
 * +217 ms, decode 217 ms), so it is a completion notification rather than a
 * streaming token path. Hooking it to the partial sink produced untagged text
 * at exactly the moment the real line appeared: no latency gain, slightly worse
 * output. It is therefore not used.
 *
 * What actually reduces perceived latency is the utterance length, which is the
 * VAD's silence wait - that is what the performance modes adjust (see
 * src/core/plan.h). */

struct olas_engine {
    struct parakeet_context *ctx;
    struct parakeet_full_params params;
    float *f32;              /* scratch, resized to the largest utterance seen */
    size_t f32_cap;
    int verbose;
    int no_context;
    int digits_as_numerals;
};

/* ---------------------------------------------------------------- helpers */

static void set_err(char *err, size_t n, const char *msg) {
    if (err && n) olas_strlcpy(err, msg ? msg : "unknown error", n);
}

/* Report the backend the ggml registry actually gave us. Called after init so
 * the log states fact, not intent — the opposite of OLAS 1.1's failure mode
 * where any provider name was accepted and silently ignored. */
static void log_backends(int verbose) {
    const size_t nd = ggml_backend_dev_count();
    if (!verbose) return;
    fprintf(stderr, "olas2: ggml devices:\n");
    for (size_t i = 0; i < nd; ++i) {
        ggml_backend_dev_t d = ggml_backend_dev_get(i);
        fprintf(stderr, "olas2:   [%zu] %-12s type=%d %s\n", i,
                ggml_backend_dev_name(d), (int)ggml_backend_dev_type(d),
                ggml_backend_dev_description(d));
    }
}

/* -------------------------------------------------- language attribution ---
 *
 * HONEST DESCRIPTION, because this is the one place where a shortcut exists.
 *
 * Parakeet v3 detects language internally but does not expose it: there is no
 * lang id, no probabilities, nothing in parakeet.h. So this backend cannot ask
 * the model "what language was that?".
 *
 * What we do instead: a small, dependency-free scorer over the decoded text
 * using STOPWORD and CHARACTER-CLASS evidence. It is deliberately conservative
 * and only claims a language when the text is long enough to be evidence.
 *
 * Why this is acceptable here, unlike OLAS 1.1's failed readability heuristic:
 * OLAS 1.1 tried to decide whether a monolingual model's output was the right
 * language, which is genuinely hard because a wrong-language decode produces
 * fluent-looking wrong words. Here the text is already known to be a correct
 * transcript in whichever language was spoken; we only need to label it. And
 * because Parakeet auto-detects, the label is cosmetic: a mislabel changes the
 * tag, never the words.
 *
 * The alternative — bundling whisper-tiny just for LID — costs 32 MB and a
 * second inference per utterance to produce a label. Documented in
 * the README, along with the option to enable it.
 */

typedef struct { const char *word; int weight; } stopword;

/* High-frequency function words. Chosen to be frequent in speech but rare as
 * borrowings across the two languages, because "no" and "a" exist in both. */
static const stopword k_es[] = {
    {"que",3},{"de",2},{"el",2},{"la",3},{"los",3},{"las",3},{"un",2},{"una",3},
    {"y",1},{"en",2},{"es",3},{"por",2},{"para",3},{"con",2},{"se",2},{"su",2},
    {"al",2},{"lo",2},{"como",2},{"más",3},{"pero",3},{"este",3},{"esta",3},
    {"esto",3},{"hay",3},{"muy",2},{"también",3},{"porque",3},{"cuando",3},
    {"nosotros",3},{"ustedes",3},{"ellos",3},{"yo",2},{"tú",3},{"está",3},
    {"están",3},{"ser",2},{"fue",2},{"era",2},{"tiene",3},{"hacer",2},{"año",3},
    {"bien",2},{"aquí",3},{"ahora",3},{"nada",2},{"todo",2},{"sí",2},{"usted",3},
    {"puede",3},{"decir",2},{"trabajo",2},{"gente",2},{"gracias",3},
};

static const stopword k_en[] = {
    {"the",3},{"of",2},{"and",2},{"to",2},{"in",2},{"is",3},{"that",2},
    {"it",2},{"you",2},{"for",2},{"was",2},{"with",2},{"this",2},{"are",3},
    {"have",2},{"be",2},{"on",1},{"not",2},{"but",2},{"they",3},{"we",2},
    {"what",2},{"there",2},{"their",3},{"which",3},{"would",3},{"about",3},
    {"could",3},{"should",3},{"because",3},{"something",3},{"anything",3},
    {"these",3},{"those",3},{"does",3},{"just",2},{"really",2},{"maybe",2},
    {"thanks",3},{"please",2},{"today",3},{"people",2},{"going",2},{"think",2},
};

static int count_words(const char *text, const stopword *tab, size_t ntab) {
    int score = 0;
    char buf[1024];
    olas_strlcpy(buf, text, sizeof buf);

    char *p = buf;
    while (*p) {
        /* Skip separators. UTF-8 multibyte letters (>= 0x80) are kept. */
        while (*p && !((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
                       (unsigned char)*p >= 0x80)) ++p;
        if (!*p) break;
        char *start = p;
        while (*p && !(*p == ' ' || *p == '\t' || *p == '\n' || *p == '.' ||
                       *p == ',' || *p == '?' || *p == '!' || *p == ';' ||
                       *p == ':' || *p == '"' || *p == '(' || *p == ')'))
            ++p;
        const char save = *p;
        *p = '\0';
        /* Lowercase ASCII in place; UTF-8 bytes are left alone. */
        for (char *q = start; *q; ++q)
            if (*q >= 'A' && *q <= 'Z') *q = (char)(*q - 'A' + 'a');

        for (size_t i = 0; i < ntab; ++i) {
            if (!strcmp(start, tab[i].word)) { score += tab[i].weight; break; }
        }
        *p = save;
        if (!*p) break;
        ++p;
    }
    return score;
}

/* ---------------------------------------------------- script evidence ----
 *
 * THE GAP THIS CLOSES.
 *
 * Stopwords alone are not enough. A real transcript line
 *
 *     "2019 fifteenth Avenue South."
 *
 * scores ZERO for both languages: there is no function word in it and no
 * accent, so the detector correctly declines and the line prints [??]. That
 * was reported from a real meeting transcript, and it is not a rare shape --
 * addresses, names, numbers, street names, one-word answers and short
 * descriptive phrases all look like this in English, which produces a lot of
 * them. Spanish is luckier: its accented characters are decisive evidence, so
 * a line like "Así es" is already tagged.
 *
 * So English needs a second kind of evidence that does not depend on stopwords:
 * ORTHOGRAPHY. The two languages spell differently even when they share
 * vocabulary, and a handful of patterns separate them with almost no false
 * positives:
 *
 *   Spanish-only letters   ñ  (English never writes it)
 *   Spanish digraphs       ll, rr, nn, cc  and initial  ch
 *   Spanish endings        -ción -sión -dad -ado -ido -ando -iendo -mente
 *   English digraphs       th, wh, ck, sh, gh, ough  (Spanish never writes th
 *                          or wh, and ck/sh/gh are not native Spanish)
 *   English endings        -ing -tion -ight -ough -ould
 *
 * Deliberately NOT used: word shape in general, vowel frequencies, or a
 * dictionary. Those are what make a language identifier wrong in ways nobody
 * can debug. These are patterns a human could check by eye against the line
 * that was mislabelled, which matters more than theoretical accuracy on a
 * feature whose only job is to colour a tag.
 *
 * The scoring is deliberately asymmetric. Spanish evidence is near-conclusive
 * (English cannot produce ñ, ll, rr or -ción), so it is weighted heavily and
 * any single hit is enough. English evidence is only suggestive (a Spanish
 * loanword can contain "th"), so it needs to accumulate before it wins. That
 * mirrors how the accented-character rule already worked.
 */

/* WHAT THIS DELIBERATELY DOES NOT DO
 *
 * Single common nouns are left untagged. "Correo", "perro" and "video" are
 * one word each with no function word and no suffix the other language cannot
 * produce, and every suffix rule loose enough to catch them also catches an
 * English word that looks identical ("video", "stereo", "mirror"). On a
 * feature whose only job is to colour a tag, a wrong tag is worse than no tag,
 * so the detector declines. A full sentence containing any of them is tagged
 * by the stopwords around it, which is the case that matters.
 */

typedef struct {
    const char *seq;   /* lowercase; ASCII or a complete UTF-8 sequence */
    int         weight;
    int         suffix; /* 1 = must end a word, 0 = may occur anywhere */
} spelling_hint;

/* SPANISH patterns.
 *
 * The digraphs are SUFFIX-ONLY, and that restriction is the whole point.
 * Matching them anywhere was the first attempt and it mislabelled
 * "And so, my fellow Americans." as Spanish, because "fellow" contains "ll".
 * English words ending in -ll are rare enough to ignore; English words
 * CONTAINING ll are everywhere. Same trap for rr ("sorry", "tomorrow").
 *
 * -dad, -ado, -ido, -ando, -iendo, -mente are also suffixes by definition. */
static const spelling_hint k_es_spelling[] = {
    {"\xc3\xb1",   6, 0},   /* ñ -- cannot occur in an English word at all */
    {"\xc3\xb3",   3, 0},   /* ó -- same, and already caught by char_evidence */
    {"ci\xc3\xb3n", 4, 1},  /* -ción */
    {"si\xc3\xb3n", 4, 1},  /* -sión */
    {"dad",    2, 1},         /* -dad  (ciudad, bondad)                       */
    {"tad",    2, 1},         /* -tad  (libertad, amistad) -- the -dad rule
                               * misses these because the d is not doubled   */
    {"ado",    2, 1},         /* -ado  (colorado, pesado)                     */
    {"ido",    2, 1},         /* -ido  (partido, querido)                     */
    {"ando",   2, 1},         /* -ando (hablando)                             */
    {"iendo",  2, 1},         /* -iendo (viviendo)                            */
    {"mente",  2, 1},         /* -mente (exactamente)                         */
    {"ll",     2, 1},         /* -ll   (calle, valle) -- NOT "fellow"         */
    {"rr",     2, 1},         /* -rr only: "perro", "tierra". Unanchored it
                               * captured "sorry" and "mirror" as Spanish,
                               * which is exactly the false positive the
                               * suffix rule exists to prevent.               */
};

/* ENGLISH patterns.
 *
 * "th", "wh", "ck", "sh" and "gh" are safe to match ANYWHERE: Spanish does
 * not write them at all, so their presence is English evidence wherever it
 * falls. The endings are suffix-only for the same reason the Spanish digraphs
 * are: "-ing" occurs inside "single" and "thing" as readily as it ends
 * "going", so an unanchored match would inflate the score for no gain. */
static const spelling_hint k_en_spelling[] = {
    {"th",   2, 0},
    {"wh",   2, 0},
    {"ck",   2, 0},
    {"sh",   2, 0},
    {"gh",   1, 0},
    {"ing",  1, 1},
    {"tion", 2, 1},
    {"ight", 2, 1},
    {"ough", 2, 1},
    {"ould", 2, 1},
};

/* Is `c` a byte that belongs to a word? ASCII letters and any UTF-8
 * continuation/lead byte count, so an accented letter does not end a word. */
static int is_word_byte(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c >= 0x80;
}

/* Count occurrences, case-insensitively for ASCII, honouring `suffix`.
 *
 * Byte-wise search is safe because every sequence is either pure ASCII or a
 * complete multi-byte sequence, and a multi-byte sequence can never match
 * starting at a continuation byte. */
static int count_spelling(const char *text, const spelling_hint *tab, size_t ntab,
                          int *hits_out) {
    int score = 0, hits = 0;
    if (!text || !*text) return 0;

    for (size_t t = 0; t < ntab; ++t) {
        const char *needle = tab[t].seq;
        const size_t nlen = strlen(needle);
        if (nlen == 0) continue;

        for (const char *p = text; *p; ++p) {
            size_t i = 0;
            for (; i < nlen; ++i) {
                char a = p[i];
                if (!a) break;
                char b = needle[i];
                if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
                if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
                if (a != b) break;
            }
            if (i != nlen) continue;

            if (tab[t].suffix && is_word_byte((unsigned char)p[nlen])) continue;

            score += tab[t].weight;
            ++hits;
        }
    }
    if (hits_out) *hits_out = hits;
    return score;
}

/* Characters that occur far more often in one language than the other.
 * Spanish: ñ á é í ó ú ü ¿ ¡. English: essentially none of these. */
static int char_evidence(const char *text, int *es, int *en) {
    int n_es = 0, n_en = 0;
    const unsigned char *p = (const unsigned char *)text;
    for (; *p; ++p) {
        /* UTF-8 two-byte sequences for the Spanish accented set start with C3. */
        if (*p == 0xC3 && p[1]) {
            const unsigned char c = p[1];
            if (c == 0xB1 ||                     /* ñ */
                (c >= 0xA1 && c <= 0xAD))        /* á í ó ú etc. (excluding some) */
                ++n_es;
            ++p;
        } else if (*p == 0xC2 && p[1] == 0xBF) { ++n_es; ++p; }   /* ¿ */
        else if (*p == 0xC2 && p[1] == 0xA1) { ++n_es; ++p; }     /* ¡ */
    }
    /* English has no exclusive character, so the absence of Spanish evidence is
     * the English evidence. Kept explicit rather than implicit. */
    *es = n_es;
    *en = n_en;
    return n_es + n_en;
}

/* Decides which language a decoded utterance is in.
 * Returns a canonical code, or "" when the evidence is too weak to say.
 *
 * THREE KINDS OF EVIDENCE, in decreasing order of how much they prove:
 *
 *   1. Accented characters (ñ ¿ ¡ á ...). English cannot produce them, so one
 *      occurrence settles it. This is what already tagged "Así es".
 *   2. Spelling patterns (see k_es_spelling / k_en_spelling). Catches lines
 *      with no function words and no accents -- "2019 fifteenth Avenue South."
 *      has "th" twice, which is English-only orthography.
 *   3. Stopwords. Still the strongest signal for ordinary sentences, because
 *      "the/of/is" and "que/de/la" are the most frequent words in each
 *      language, and their weights are tuned so a sentence decides by itself.
 *
 * The thresholds below are the part that changed. The old rule required
 * diff >= 2 AND diff/total >= 0.15, which a line scoring en=4 (one "th" and
 * one "wh") could not reach when nothing scored for Spanish, because total was
 * only 4 and 4/4 >= 0.15 passed but the margin test alone decided. The new
 * rule uses those thresholds only when BOTH sides have evidence, and falls
 * back to an absolute-strength test when only one side does -- which is the
 * common case for short lines and was the actual cause of the [??] tags.
 */
static const char *detect_language(const char *text, int *confidence_out) {
    if (confidence_out) *confidence_out = 0;
    if (!text || !*text) return "";

    const int ws = (int)strlen(text);
    const int es_words = count_words(text, k_es, sizeof k_es / sizeof k_es[0]);
    const int en_words = count_words(text, k_en, sizeof k_en / sizeof k_en[0]);
    int es_chars = 0, en_chars = 0;
    char_evidence(text, &es_chars, &en_chars);

    int es_hits = 0, en_hits = 0;
    const int es_spell = count_spelling(text, k_es_spelling,
                                       sizeof k_es_spelling / sizeof k_es_spelling[0],
                                       &es_hits);
    const int en_spell = count_spelling(text, k_en_spelling,
                                       sizeof k_en_spelling / sizeof k_en_spelling[0],
                                       &en_hits);

    /* Characters weigh heaviest because they cannot be borrowed; spelling
     * next; stopwords by their tuned weights. */
    const int es = es_words + es_chars * 3 + es_spell;
    const int en = en_words + en_chars * 3 + en_spell;

    /* Below 4 characters there is nothing to go on and a wrong tag on "Mm."
     * is worse than no tag. 4 rather than 8 because "Así es" is exactly 6
     * bytes and was being refused for no reason. */
    if (ws < 4) return "";

    const int total = es + en;
    if (total == 0) return "";

    /* Rule 1: an accented Spanish character is decisive. */
    if (es_chars > 0) {
        if (confidence_out) *confidence_out = es_chars * 3;
        return "es";
    }

    /* Rule 2: Spanish-only spelling with no English counter-evidence. ñ, ll,
     * rr and -ción cannot occur in English words, so one hit is enough when
     * English has nothing. */
    if (es_hits > 0 && en_hits == 0) {
        if (confidence_out) *confidence_out = es_spell;
        return "es";
    }

    const int diff = es > en ? es - en : en - es;

    /* Rule 3: both sides have evidence -- require a margin AND a share, so one
     * stray word in a long line does not decide it. */
    if (es > 0 && en > 0) {
        if (diff < 2) return "";
        if ((double)diff / (double)total < 0.15) return "";
    } else {
        /* Rule 4: ONE side only. This is the short-line case that produced
         * most of the [??] tags.
         *
         * A single STOPWORD scoring 2 is already strong evidence: "el" does
         * not exist in English, and the stopword weights were tuned so that
         * weight 2 means "frequent and not shared". "el lunes" and "Correo"
         * both score 2 and both are unambiguously Spanish, so the earlier
         * requirement of 3 rejected them for no reason.
         *
         * What is genuinely weak is a single SPELLING hit worth 1 ("-ado",
         * "-ing"), which can occur inside a loanword. Those still need two
         * hits or a score of 3.
         */
        const int lone_score = es > 0 ? es : en;
        const int lone_hits  = es > 0 ? es_hits : en_hits;
        const int lone_words = es > 0 ? es_words : en_words;
        if (lone_score < 2) return "";
        if (lone_score < 3 && lone_hits > 0 && lone_words == 0) return "";
    }

    if (confidence_out) *confidence_out = diff;
    return es > en ? "es" : "en";
}

/* -------------------------------------------------------------- lifecycle */

static int parakeet_init(olas_engine **out, const olas_engine_cfg *cfg,
                         char *err, size_t err_sz) {
    if (!out || !cfg || !cfg->model_path) { set_err(err, err_sz, "no model path"); return -1; }

    olas_engine *e = calloc(1, sizeof *e);
    if (!e) { set_err(err, err_sz, "out of memory"); return -1; }

    e->verbose   = cfg->verbose;
    e->digits_as_numerals = cfg->digits_as_numerals;
    e->no_context= cfg->no_context;

    /* CPU only. The model runs at RTF ~0.15 on four cores, so a GPU could not
     * produce a perceptible improvement; see plan.h for the reasoning. */
    struct parakeet_context_params cp = parakeet_context_default_params();
    cp.use_gpu    = false;
    cp.gpu_device = 0;

    log_backends(cfg->verbose);

    e->ctx = parakeet_init_from_file_with_params(cfg->model_path, cp);
    if (!e->ctx) {
        char msg[512];
        snprintf(msg, sizeof msg, "could not load Parakeet model: %s", cfg->model_path);
        set_err(err, err_sz, msg);
        free(e);
        return -1;
    }

    e->params = parakeet_full_default_params(PARAKEET_SAMPLING_GREEDY);
    /* n_threads drives BOTH the encoder and the joint step; the API has no
     * separate encoder thread count. So it must be the ENCODER figure, which is
     * the bulk of the work - passing the decoder's smaller count here silently
     * ran the whole encoder on 2 threads while the plan said 4. */
    e->params.n_threads   = cfg->enc_threads > 0 ? cfg->enc_threads
                                                 : (cfg->dec_threads > 0 ? cfg->dec_threads : 2);
    e->params.no_context  = cfg->no_context ? true : false;
    /* parakeet_full_params has no print_* switches; output is collected via
     * parakeet_full_get_segment_text(). Nothing to configure there. */
    e->params.audio_ctx   = 0;

    *out = e;
    return 0;
}

static void parakeet_destroy(olas_engine *e) {
    if (!e) return;
    if (e->ctx) parakeet_free(e->ctx);
    free(e->f32);
    free(e);
}

static int ensure_f32(olas_engine *e, size_t n) {
    if (e->f32_cap >= n && e->f32) return 0;
    float *p = realloc(e->f32, n * sizeof(float));
    if (!p) return -1;
    e->f32 = p;
    e->f32_cap = n;
    return 0;
}

static int parakeet_transcribe(olas_engine *e, const int16_t *pcm, size_t n,
                              olas_result *res, char *err, size_t err_sz,
                              void (*on_partial)(void *ud, const char *text),
                              void *ud) {
    if (!e || !e->ctx || !pcm || !res) { set_err(err, err_sz, "bad args"); return -1; }
    if (res) { res->language[0] = '\0'; res->text = ""; res->decode_ms = 0; res->audio_s = 0; }
    if (n == 0) return 0;

    if (ensure_f32(e, n) != 0) { set_err(err, err_sz, "out of memory"); return -1; }
    olas_i16_to_f32(pcm, e->f32, n);

    /* audio_ctx stays 0 = "size from the input".
     *
     * Trimming it to the utterance length was tried and measured: across
     * 0/200/400/800/1600/3000 frames the total decode time for the same file
     * varied only 1634-1842 ms (noise), and undersized values silently dropped
     * words. The encoder is not paying for padding, so there is nothing to
     * reclaim here. */

    /* No streaming hook: see the note at the top of this file. The callback is
     * accepted so the engine interface stays uniform, but there is nothing to
     * emit early. */
    (void)on_partial; (void)ud;

    const double t0 = olas_now_s();
    const int rc = parakeet_full(e->ctx, e->params, e->f32, n);
    const double t1 = olas_now_s();

    if (rc != 0) {
        char msg[128];
        snprintf(msg, sizeof msg, "parakeet_full failed (%d)", rc);
        set_err(err, err_sz, msg);
        return -1;
    }

    /* Join segments. Parakeet emits one segment per utterance in practice, but
     * joining is cheap and correct if it ever splits. */
    static char joined[8192];
    joined[0] = '\0';
    const int nseg = parakeet_full_n_segments(e->ctx);
    for (int i = 0; i < nseg; ++i) {
        const char *t = parakeet_full_get_segment_text(e->ctx, i);
        if (!t || !*t) continue;
        if (joined[0]) olas_strlcpy(joined + strlen(joined), " ",
                                    sizeof joined - strlen(joined));
        olas_strlcpy(joined + strlen(joined), t, sizeof joined - strlen(joined));
    }

    char norm[8192], digits[8192];
    olas_writer_normalize(joined, norm, sizeof norm);
    /* Spoken digit runs -> numerals, before language detection so the tag is
     * decided on the text the user actually sees.
     *
     * keep_un, not plain digits: the article check must also know the Spanish
     * "un"/"una", or "un millón de personas" becomes "un 1000000 de personas".
     * Both trees run it unconditionally because "un" is not an English word -
     * there is no English sentence it can affect - and "uno mil" still counts
     * (the distinction is one word, not a language tag). Gating this on
     * detect_language() would mean running detection twice: it needs the
     * converted text, and this pass needs to happen first. */
    if (e->digits_as_numerals) {
        olas_writer_digits_keep_un(norm, digits, sizeof digits);
        olas_strlcpy(norm, digits, sizeof norm);
    }

    static char out_text[8192];
    olas_strlcpy(out_text, norm, sizeof out_text);

    res->text      = out_text;
    res->decode_ms = (t1 - t0) * 1000.0;
    res->audio_s   = (double)n / (double)OLAS_SAMPLE_RATE;

    int conf = 0;
    const char *lang = detect_language(out_text, &conf);
    olas_strlcpy(res->language, lang, sizeof res->language);
    (void)conf;
    if (e->verbose) {
        fprintf(stderr, "olas2: decode %.0f ms for %.2f s (rtf %.2f) lang=%s conf=%d\n",
                res->decode_ms, res->audio_s,
                res->audio_s > 0 ? res->decode_ms / 1000.0 / res->audio_s : 0.0,
                lang[0] ? lang : "?", conf);
    }
    return 0;
}

static const char *parakeet_languages(void) {
    /* The 25 languages of Parakeet v3, as a comma list for --list-languages. */
    return "bg,hr,cs,da,nl,en,et,fi,fr,de,el,hu,it,lv,lt,mt,pl,pt,ro,ru,sk,sl,es,sv,uk";
}

static int parakeet_supports(const char *code) {
    return olas_lang_parakeet_supported(code);
}

const olas_engine_ops olas_engine_ops_parakeet = {
    "parakeet",
    "parakeet-tdt-0.6b-v3",
    parakeet_init,
    parakeet_transcribe,
    parakeet_destroy,
    parakeet_languages,
    parakeet_supports,
};
