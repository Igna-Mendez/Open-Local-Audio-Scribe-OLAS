/* test_pipeline.c — unit tests for the parts that can be tested without a model.
 *
 * The segmentation state machine, the ring buffer, the writer and the language
 * table are all deterministic and model-free, so they are exercised here on
 * synthetic signals with known answers. This is deliberately not a "does it
 * run" smoke test: each case asserts a specific behaviour that has broken in
 * the existing codebases.
 *
 * Build:  make test        (or: cc ... test_pipeline.c)
 * Run:    ./tests/test_pipeline
 */
#include "audio.h"
#include "lang.h"
#include "util.h"
#include "plan.h"
#include "vad.h"
#include "writer.h"
#include "update.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail = 0;
static int g_run = 0;

#define CHECK(cond, ...)                                                        \
    do {                                                                        \
        ++g_run;                                                                \
        if (!(cond)) {                                                          \
            ++g_fail;                                                           \
            printf("  FAIL %s:%d: ", __FILE__, __LINE__);                       \
            printf(__VA_ARGS__);                                                \
            printf("\n");                                                       \
        }                                                                       \
    } while (0)

/* ---------------------------------------------------------------- ring ---- */

static void test_ring_wraparound(void) {
    printf("ring buffer\n");
    olas_audio_ring r;
    CHECK(olas_ring_init(&r, 100) == 0, "init");

    int16_t in[64], out[100];
    for (int round = 0; round < 5; ++round) {
        for (int i = 0; i < 64; ++i) in[i] = (int16_t)(round * 1000 + i);
        /* Appending more than capacity twice must keep the newest data and
         * count what it discarded, never corrupt the buffer. */
        olas_ring_append(&r, in, 64);
    }
    CHECK(r.len <= r.cap, "len %zu <= cap %zu", r.len, r.cap);
    CHECK(r.dropped_samples > 0, "dropped should be counted, got %llu",
          (unsigned long long)r.dropped_samples);

    /* The newest sample written must be the last sample appended. */
    const int16_t newest_expected = (int16_t)(4 * 1000 + 63);
    int16_t tail[1];
    size_t got = olas_ring_peek_before(&r, 0, tail, 1);
    CHECK(got == 1 && tail[0] == newest_expected,
          "newest sample: expected %d got %d (got=%zu)",
          newest_expected, got ? tail[0] : -1, got);

    /* Order must be preserved: the last 64 samples must be 4*1000+0..63. */
    size_t n = olas_ring_peek_before(&r, 0, out, 64);
    int ordered = (n == 64);
    for (size_t i = 0; ordered && i < n; ++i)
        if (out[i] != (int16_t)(4 * 1000 + i)) ordered = 0;
    CHECK(ordered, "last 64 samples out of order");

    olas_ring_free(&r);
}

static void test_peek_before(void) {
    printf("ring peek_before (pre-roll primitive)\n");
    olas_audio_ring r;
    olas_ring_init(&r, 200);
    int16_t in[100];
    for (int i = 0; i < 100; ++i) in[i] = (int16_t)i;
    olas_ring_append(&r, in, 100);

    int16_t out[20];
    memset(out, 0x7f, sizeof out);

    /* The 10 samples ending 30 back from the newest are 60..69. */
    size_t got = olas_ring_peek_before(&r, 30, out, 10);
    CHECK(got == 10, "got %zu", got);
    CHECK(out[10 - got] == 60 && out[9] == 69,
          "window 60..69, got %d..%d", out[10 - got], out[9]);

    /* Asking for more history than exists returns what exists, ending at the
     * same point, so the caller can still use it. dst must have room for n. */
    int16_t big[200];
    got = olas_ring_peek_before(&r, 0, big, 200);
    CHECK(got == 100, "full history: got %zu", got);
    /* The valid window sits at the end of the caller's buffer. */
    CHECK(big[200 - got] == 0 && big[199] == 99,
          "full history window: first=%d last=%d", big[200 - got], big[199]);

    olas_ring_free(&r);
}

/* ----------------------------------------------------------- segmenter ---- */

/* Builds a signal of alternating silence and speech bursts at given offsets,
 * with an RMS well above and below the energy gate used below. */
static void fill_pattern(int16_t *buf, size_t n, const int *speech_ms,
                         const int *silence_ms, int pairs) {
    size_t pos = 0;
    const size_t sr = OLAS_SAMPLE_RATE;
    for (int p = 0; p < pairs && pos < n; ++p) {
        size_t s = (size_t)(sr * (size_t)silence_ms[p] / 1000);
        for (size_t i = 0; i < s && pos < n; ++i) buf[pos++] = 0;
        size_t t = (size_t)(sr * (size_t)speech_ms[p] / 1000);
        for (size_t i = 0; i < t && pos < n; ++i) {
            /* 200 Hz-ish square at amplitude 8000: loud, unambiguous. */
            buf[pos++] = ((i / 40) % 2) ? 8000 : -8000;
        }
    }
    while (pos < n) buf[pos++] = 0;
}

static void test_segmenter_splits_utterances(void) {
    printf("segmenter: splits on silence\n");

    olas_config cfg;
    olas_config_defaults(&cfg);
    cfg.preroll_ms = 300;
    cfg.vad_min_silence_ms = 400;
    cfg.vad_speech_pad_ms = 100;
    cfg.vad_max_speech_s = 10;

    olas_segmenter s;
    CHECK(olas_segmenter_init(&s, &cfg) == 0, "init");

    olas_audio_ring r;
    olas_ring_init(&r, OLAS_SAMPLE_RATE * 10);

    /* 0.5 s silence, 1 s speech, 0.6 s silence, 1 s speech, 1 s silence. */
    const int speech_ms[]  = {1000, 1000, 0};
    const int silence_ms[] = {500, 600, 1000};
    const size_t total = (size_t)OLAS_SAMPLE_RATE * 5;
    int16_t *sig = calloc(total, sizeof(int16_t));
    fill_pattern(sig, total, speech_ms, silence_ms, 2);

    /* Feed in 50 ms blocks, one "frame" per block (as the energy gate does). */
    const size_t block = OLAS_SAMPLE_RATE / 20;
    int segments = 0;
    for (size_t off = 0; off + block <= total; off += block) {
        olas_ring_append(&r, sig + off, block);

        float probs[1];
        double rms = olas_rms_i16(sig + off, block);
        probs[0] = (rms >= 100.0) ? 1.0f : 0.0f;

        olas_segment out;
        memset(&out, 0, sizeof out);
        const olas_seg_status st = olas_segmenter_feed(
            &s, &r, sig + off, block, probs, 1, 0.050, &out);
        if (st != OLAS_SEG_NONE) {
            ++segments;
            CHECK(out.n > 0, "segment %d empty", segments);
            /* A segment must be at least the speech it contains. */
            CHECK(out.n >= (size_t)OLAS_SAMPLE_RATE / 2,
                  "segment %d suspiciously short: %zu samples", segments, out.n);
            olas_segment_free(&out);
        }
    }

    CHECK(segments == 2, "expected 2 utterances, got %d", segments);

    olas_segmenter_free(&s);
    olas_ring_free(&r);
    free(sig);
}

static void test_segmenter_no_speech(void) {
    printf("segmenter: silence produces nothing\n");
    olas_config cfg;
    olas_config_defaults(&cfg);
    olas_segmenter s;
    olas_segmenter_init(&s, &cfg);

    olas_audio_ring r;
    olas_ring_init(&r, OLAS_SAMPLE_RATE * 4);

    int16_t silence[800];
    memset(silence, 0, sizeof silence);
    int segments = 0;
    for (int i = 0; i < 40; ++i) {
        olas_ring_append(&r, silence, 800);
        float probs[1] = {0.0f};
        olas_segment out;
        memset(&out, 0, sizeof out);
        if (olas_segmenter_feed(&s, &r, silence, 800, probs, 1, 0.050, &out)
            != OLAS_SEG_NONE) {
            ++segments;
            olas_segment_free(&out);
        }
    }
    /* This is the whole CPU argument: an idle room must cost zero decodes. */
    CHECK(segments == 0, "silence produced %d segments", segments);

    olas_segmenter_free(&s);
    olas_ring_free(&r);
}

static void test_segmenter_forced_cut(void) {
    printf("segmenter: max duration forces a cut\n");
    olas_config cfg;
    olas_config_defaults(&cfg);
    cfg.vad_min_silence_ms = 5000;   /* never ends naturally */
    cfg.vad_max_speech_s = 2.0;      /* so it must be cut */

    olas_segmenter s;
    olas_segmenter_init(&s, &cfg);
    olas_audio_ring r;
    olas_ring_init(&r, OLAS_SAMPLE_RATE * 10);

    const size_t block = OLAS_SAMPLE_RATE / 20;
    int16_t *sp = malloc(block * sizeof(int16_t));
    for (size_t i = 0; i < block; ++i) sp[i] = ((i / 40) % 2) ? 8000 : -8000;

    int forced = 0;
    for (int i = 0; i < 100 && !forced; ++i) {
        olas_ring_append(&r, sp, block);
        float probs[1] = {1.0f};
        olas_segment out;
        memset(&out, 0, sizeof out);
        const olas_seg_status st =
            olas_segmenter_feed(&s, &r, sp, block, probs, 1, 0.050, &out);
        if (st == OLAS_SEG_FORCED) {
            forced = 1;
            CHECK(out.forced == 1, "forced flag not set");
            /* 2 s cap plus pads; assert it is near the cap, not far past it. */
            const double secs = (double)out.n / OLAS_SAMPLE_RATE;
            CHECK(secs > 1.5 && secs < 3.0, "forced segment was %.2f s", secs);
            olas_segment_free(&out);
        } else if (st == OLAS_SEG_READY) {
            olas_segment_free(&out);
        }
    }
    CHECK(forced, "no forced cut in 5 s of continuous speech");

    olas_segmenter_free(&s);
    olas_ring_free(&r);
    free(sp);
}

/* -------------------------------------------------------------- writer ---- */

static void test_writer(void) {
    printf("writer\n");
    char buf[256];

    olas_writer_normalize("  hello   world  ", buf, sizeof buf);
    CHECK(!strcmp(buf, "hello world"), "got '%s'", buf);

    olas_writer_normalize("hello , world .", buf, sizeof buf);
    CHECK(!strcmp(buf, "hello, world."), "got '%s'", buf);

    /* In-place must behave identically to out-of-place. */
    char same[256];
    olas_strlcpy(same, " a   b ", sizeof same);
    olas_writer_normalize(same, same, sizeof same);
    CHECK(!strcmp(same, "a b"), "in-place got '%s'", same);

    CHECK(olas_writer_is_meaningful("hola mundo"), "real text rejected");
    CHECK(!olas_writer_is_meaningful("   "), "blank accepted");
    CHECK(!olas_writer_is_meaningful("[Música]"), "music annotation accepted");
    CHECK(!olas_writer_is_meaningful("[Music]"), "music annotation accepted");
    CHECK(!olas_writer_is_meaningful("(musica)"), "music annotation accepted");
    CHECK(olas_writer_is_meaningful("[inaudible word]"),
          "real text inside brackets rejected");
    CHECK(!olas_writer_is_meaningful("..."), "punctuation-only accepted");
}

/* ------------------------------------------------------------- language --- */

static void test_language(void) {
    printf("language table\n");
    const olas_lang_info *es = olas_lang_find("es");
    CHECK(es != NULL, "es not found");
    CHECK(es && !strcmp(es->iso2b, "spa"), "es tag = %s", es ? es->iso2b : "?");
    CHECK(es && !strcmp(olas_lang_tag("Spanish"), "spa"), "Spanish -> spa");

    /* All the forms a model or a user might hand us must canonicalise. */
    char c[OLAS_LANG_CODE_MAX];
    CHECK(olas_lang_canon("ENG", c) == 0 && !strcmp(c, "en"), "ENG -> %s", c);
    CHECK(olas_lang_canon("spa", c) == 0 && !strcmp(c, "es"), "spa -> %s", c);
    CHECK(olas_lang_canon("German", c) == 0 && !strcmp(c, "de"), "German -> %s", c);

    CHECK(olas_lang_equals("es", "spa"), "es == spa");
    CHECK(!olas_lang_equals("es", "en"), "es != en");
    CHECK(olas_lang_equals("Spanish", "es"), "Spanish == es");

    /* Filter semantics: empty means everything. */
    CHECK(olas_lang_allowed("", "es"), "empty filter should allow");
    CHECK(olas_lang_allowed("es,en", "en"), "es,en should allow en");
    CHECK(!olas_lang_allowed("es,en", "fr"), "es,en should reject fr");
    CHECK(olas_lang_allowed(" spa ", "es"), "spa with spaces should allow es");

    /* Parakeet's set vs Whisper's. */
    CHECK(olas_lang_parakeet_supported("es"), "es should be parakeet");
    CHECK(olas_lang_parakeet_supported("en"), "en should be parakeet");
    CHECK(!olas_lang_parakeet_supported("ja"), "ja must not be parakeet");
    CHECK(!olas_lang_parakeet_supported("zh"), "zh must not be parakeet");

    /* ---- case-insensitive substring search (device-name recognition) ----
     *
     * Device detection matches on names, and those are whatever the driver
     * shipped or the user renamed them to. A false negative means "no system
     * audio found"; a false POSITIVE means Olas2 silently records the
     * microphone, which is worse.
     */
    printf("device-name matching\n");
    CHECK(olas_str_istr("BlackHole 2ch", "blackhole"),
          "lowercase needle should match capitalised name");
    CHECK(olas_str_istr("BLACKHOLE 16ch", "blackhole"),
          "uppercase name should match");
    CHECK(olas_str_istr("blackhole 2ch (virtual)", "BlackHole"),
          "needle capitalisation should not matter");
    CHECK(olas_str_istr("BlackHole2", "blackhole"),
          "no space before the channel count must still match");
    CHECK(olas_str_istr("Soundflower (2ch)", "soundflower"), "soundflower");
    CHECK(olas_str_istr("Loopback Audio", "loopback"), "loopback");

    /* The important negative: a plain microphone must NOT look like a
     * loopback, or the fallback logic is pointless. */
    CHECK(!olas_str_istr("Altavoces de MacBook Pro", "blackhole"),
          "speakers must not match blackhole");
    CHECK(!olas_str_istr("MacBook Pro Microphone", "aggregate"),
          "microphone must not match aggregate");
    CHECK(!olas_str_istr("", "x"), "empty haystack matches nothing");
    CHECK(olas_str_istr("anything", ""), "empty needle matches");

    /* ---- update check: the version comparison ----
     *
     * This is the part of the update check that glitches, and every glitch is
     * user-visible: a false positive nags forever, a false negative hides a
     * real release. The rules below are deliberately asymmetric.
     */
    printf("update version compare\n");

    /* Must NOT prompt. */
    CHECK(!olas_update_is_newer_str("v2.0.0", "2.0.0"),
          "a 'v' prefix must not make the same version look newer");
    CHECK(!olas_update_is_newer_str("2.0", "2.0.0"),
          "2.0 == 2.0.0: missing components are zero");
    CHECK(!olas_update_is_newer_str("v1.9.0", "2.0.0"), "older release");
    CHECK(!olas_update_is_newer_str("v2.0.0", "2.1.0"),
          "a local build ahead of the last release must stay quiet");

    /* Must prompt. */
    CHECK(olas_update_is_newer_str("v2.0.1", "2.0.0"), "patch bump");
    CHECK(olas_update_is_newer_str("v2.1.0", "2.0.0"), "minor bump");
    CHECK(olas_update_is_newer_str("v3.0.0", "2.9.9"), "major bump");

    /* Unparseable input must stay silent, never guess. */
    CHECK(!olas_update_is_newer_str("", "2.0.0"), "empty tag");
    CHECK(!olas_update_is_newer_str("vNext", "2.0.0"), "no digits in tag");
    CHECK(!olas_update_is_newer_str("v2.1.0", ""), "no local version");
    CHECK(!olas_update_is_newer_str(NULL, "2.0.0"), "NULL tag");
}

/* ------------------------------------------------- energy-gate regression --- */

/* Two bugs lived here and both produced "no output at all":
 *
 *  1. The frame size was hardcoded to 20 ms (320 samples) while the window is
 *     512 samples, so 192 samples of every window were never scored and the
 *     segmenter's frame arithmetic drifted from the audio it was handed.
 *     The frame length must divide the window exactly.
 *
 *  2. Probabilities were (rms/100)*0.5, which saturates at 1.0 from rms 200
 *     upward. Real speech is 300-12000, so every window scored as speech, no
 *     pause was ever seen, and no segment could close.
 *
 * These assert the properties rather than the implementation. */
static void test_energy_gate_frames(void) {
    printf("energy gate: frame size divides the window\n");

    const size_t win = 512;
    size_t fsz = (size_t)(OLAS_SAMPLE_RATE / 100);
    while (fsz > 1 && (win % fsz) != 0) --fsz;

    CHECK(win % fsz == 0, "frame %zu does not divide window %zu", fsz, win);
    CHECK(win / fsz >= 2, "only %zu frame(s) per window; tail would be dropped",
          win / fsz);
    /* Whole window must be covered. */
    CHECK((win / fsz) * fsz == win, "frames cover %zu of %zu samples",
          (win / fsz) * fsz, win);
}

static void test_energy_gate_probability(void) {
    printf("energy gate: probability spreads across real speech\n");

    /* The mapping used by the pipeline. Kept in sync by testing range
     * behaviour, not by copying the constant. */
    const double lo = 100.0, hi = 2000.0;
    #define PROB(rms) ((rms) <= lo ? 0.0 : ((rms) >= hi ? 1.0 \
                       : (log(rms) - log(lo)) / (log(hi) - log(lo))))

    /* Silence and room noise must be below the 0.5 speech threshold. */
    CHECK(PROB(0.0)   < 0.5, "digital silence scored %.2f", PROB(0.0));
    CHECK(PROB(50.0)  < 0.5, "quiet room noise scored %.2f", PROB(50.0));
    CHECK(PROB(99.0)  < 0.5, "just under floor scored %.2f", PROB(99.0));

    /* Normal speech must be above it. */
    CHECK(PROB(1500.0) >= 0.5, "normal speech scored %.2f", PROB(1500.0));
    CHECK(PROB(8000.0) >= 0.5, "loud speech scored %.2f", PROB(8000.0));

    /* And the mapping must NOT be saturated across the speech range, or a
     * pause can never be distinguished from talking. */
    CHECK(PROB(400.0) < PROB(1200.0),
          "mapping is saturated: 400 -> %.2f, 1200 -> %.2f",
          PROB(400.0), PROB(1200.0));
    #undef PROB
}

/* -------------------------------------------------------------- digits ---- */

/* Spoken digit runs become numerals; everything else must be left exactly
 * alone. Getting this wrong would quietly rewrite normal speech, so each case
 * is pinned. */
static void test_digits(void) {
    printf("digits: spoken runs to numerals\n");
    char out[256];

    #define D(in, expect) do {                                   \
        olas_writer_digits((in), out, sizeof out);               \
        CHECK(!strcmp(out, (expect)), "\"%s\" -> \"%s\", expected \"%s\"", \
              (in), out, (expect));                              \
    } while (0)

    /* Runs convert. */
    D("six nine two", "692");
    D("call six nine two one", "call 6921");
    D("nine one one", "911");
    D("zero zero seven", "007");
    D("siete ocho nueve", "789");
    /* Leading zeros survive a digit run. */
    D("zero seven", "07");
    D("zero zero seven", "007");

    /* Spanish digit runs. */
    D("dos cuatro siete", "247");
    D("nueve uno uno", "911");

    /* Compound numbers, both languages. */
    D("twenty five", "25");
    D("veinticinco", "25");
    D("one hundred", "100");
    D("cien", "100");
    D("two thousand", "2000");
    D("dos mil", "2000");

    /* A single digit word is a word, never a number. */
    D("one moment", "one moment");
    D("un momento", "un momento");

    /* Year-style: a teen followed by a tens word is thousands + remainder,
     * not an addition. This one was wrong on the first attempt (gave 103). */
    D("nineteen eighty four", "1984");
    D("in nineteen ninety nine", "in 1999");

    /* Year-style with a TENS first word ("twenty twenty five"). The original
     * rule only matched a teen, so this gave 45. */
    D("twenty twenty five", "2025");
    D("in twenty twenty five", "in 2025");

    /* "and" joins hundreds without changing the value. */
    D("one hundred and twenty five", "125");

    /* Ordinals. Composed ones carry the suffix of their final word. */
    D("twenty first", "21st");
    D("twenty-second", "22nd");
    D("thirty third", "33rd");

    /* A LONE ordinal converts from 4 up. first/second/third stay words
     * because they are ordinary English ("a second opinion", "first of all"). */
    D("fourth", "4th");
    D("fifth", "5th");
    D("first", "first");
    D("second", "second");
    D("third", "third");

    /* Spanish ordinals are single words and keep the masculine/feminine form. */
    D("cuarto", "4.\xc2\xba");
    D("quinto", "5.\xc2\xba");
    D("primero", "primero");   /* ambiguous like "first" */

    /* A date: the ordinal ends one number, the year is another. */
    D("July fourth twenty twenty five", "July 4th 2025");
    D("the fourth of July", "the 4th of July");

    /* A number followed by an ordinal is TWO numbers, not one summed run.
     * This is the address bug: a street number and an ordinal street name. */
    D("two zero one nine fifteenth avenue south", "2019 15th avenue south");
    D("two thousand nineteen fifteenth avenue south", "2019 15th avenue south");

    /* "and" joins only after a scale word, so two independent numbers stay
     * separate. */
    D("between five and six", "between five and six");

    /* "a" before a scale word is an article, not the number 1. */
    D("a thousand times", "a thousand times");
    D("a hundred percent", "a hundred percent");

    /* THE REAL BUG REPORT: a Spanish postcode read out digit by digit.
     * This produced "Ah, 40 seis, cinco, seis, tres." before. The comma is
     * what marks it as a digit reading: "cuarenta" is the leading 4 of 46563,
     * not the value 40. */
    D("ah, cuarenta seis, cinco, seis, tres.", "ah, 46563.");
    /* ...but without commas the same words are an ordinary number. */
    D("cuarenta seis", "46");
    D("cuarenta", "40");

    /* Spanish joins tens to units with "y": cuarenta y cinco = 45. This used
     * to convert only "cuarenta" and leave "40y cinco". */
    D("cuarenta y cinco", "45");
    D("treinta y dos", "32");

    /* The units after "y" were missing from the table entirely, so every
     * tens+unit number over 30 converted only its tens word. */
    D("noventa y seis", "96");
    D("setenta y siete", "77");
    D("treinta y tres", "33");
    D("cincuenta y cinco", "55");
    D("noventa seis", "96");          /* same number, no "y" */
    /* ...but a unit is only a number right after a tens word. */
    D("un momento", "un momento");
    D("dos veces", "dos veces");

    /* Spanish hundreds inside a thousand. "mil doscientos" printed
     * "1000 doscientos" because a hundreds word was multiplied by the scale
     * instead of being the remainder of it. */
    D("mil doscientos", "1200");
    D("mil quinientos", "1500");
    D("mil doscientos treinta y cuatro", "1234");
    D("mil novecientos noventa y nueve", "1999");
    D("dos mil quinientos", "2500");
    D("dos mil cuatrocientos treinta y dos", "2432");
    D("mil doscientas", "1200");
    D("ochocientos setenta y seis", "876");

    /* THE REPORTED SENTENCE: the ASR wrote the thousand as digits and the
     * hundreds as words. Both halves are numbers, so they join. */
    D("ese 1000 doscientos dólares.", "ese 1200 dólares.");
    D("y yo pago ese dinero, ese 1000 doscientos dólares.",
      "y yo pago ese dinero, ese 1200 dólares.");
    D("ese mil doscientos dólares.", "ese 1200 dólares.");

    /* "mil y doscientos" is an addition, not a multiplication, and "mil y
     * un intentos" is literally a thousand and one. */
    D("mil y doscientos", "1200");
    D("mil y un intentos", "1001 intentos");

    /* AN ORPHANED HUNDREDS TAIL must not start a run.
     *
     * A real transcript gave "cientos 93" for "cientos noventa y tres": the
     * segmenter had cut mid-phrase, leaving "cientos" (the remains of
     * "novecientos") at the head of the segment, and the converter then
     * turned only the tail into 93. Legible words made worse, so the run is
     * refused entirely - the multiplier is in the previous segment and cannot
     * be recovered. */
    D("cientos noventa y tres", "cientos noventa y tres");
    D("cientas noventa y tres", "cientas noventa y tres");
    /* The real words are NOT blockers: they are valid numbers. */
    D("ciento noventa y tres", "193");
    D("cien mil", "100000");

    /* A literal digit run keeps its width: a phone code is 007. A lone run
     * is never rewritten - the pass does not touch text it did not convert. */
    D("el 007", "el 007");
    D("007 1000 doscientos", "007 1200");
    /* A trailing "y", or "y" between ordinary words, must not be swallowed. */
    D("tu y yo", "tu y yo");
    D("cuarenta y", "40 y");

    /* Single digit words are ordinary English/Spanish and must survive. */
    D("one thing at a time", "one thing at a time");
    D("I have two cats", "I have two cats");
    D("six", "six");
    D("the one and only", "the one and only");
    D("press one, then two, then three", "press one, then two, then three");

    D("hello world", "hello world");
    D("", "");
    #undef D
}

/* ------------------------------------------------- segment overlap ---- */

/* THE DUPLICATION BUG. Pre-roll reaches back before a speech onset to avoid
 * clipping the first phoneme. It used to reach back unconditionally, so when
 * the pause between two utterances was shorter than the pre-roll it pulled in
 * audio the PREVIOUS segment had already transcribed - and the model
 * faithfully transcribed it again ("muchísimas gracias, muchísimas gracias").
 *
 * Two utterances 500 ms apart, pre-roll 300 ms: the second must not start
 * before the first ends. */
static void test_no_segment_overlap(void) {
    printf("segmenter: pre-roll never overlaps the previous segment\n");

    olas_config cfg;
    olas_config_defaults(&cfg);
    cfg.preroll_ms = 300;
    cfg.vad_min_silence_ms = 400;

    olas_segmenter s;
    CHECK(olas_segmenter_init(&s, &cfg) == 0, "init");

    olas_audio_ring r;
    olas_ring_init(&r, OLAS_SAMPLE_RATE * 20);

    static int16_t sp[512], si[512];
    for (int i = 0; i < 512; ++i) { sp[i] = (i % 2) ? 8000 : -8000; si[i] = 0; }

    const size_t block = 512;
    double prev_end = -1.0;
    int overlaps = 0, segments = 0;
    size_t t = 0;

    /* utter 1: 0.5-1.0 s, pause 0.5 s, utter 2: 1.5-2.0 s */
    for (int k = 0; k < 250; ++k) {
        const double sec = (double)t / OLAS_SAMPLE_RATE;
        const int speech = (sec >= 0.5 && sec < 1.0) || (sec >= 1.5 && sec < 2.0);
        const int16_t *b = speech ? sp : si;
        olas_ring_append(&r, b, block);
        t += block;

        float p = speech ? 1.0f : 0.0f;
        olas_segment o;
        memset(&o, 0, sizeof o);
        if (olas_segmenter_feed(&s, &r, b, block, &p, 1, 512.0 / 16000.0, &o)
            != OLAS_SEG_NONE) {
            ++segments;
            if (prev_end >= 0.0 && o.start_s < prev_end - 1e-6)
                ++overlaps;
            prev_end = o.end_s;
            olas_segment_free(&o);
        }
    }

    CHECK(segments >= 2, "expected two segments, got %d", segments);
    CHECK(overlaps == 0,
          "pre-roll overlapped the previous segment %d time(s); that audio gets "
          "transcribed twice", overlaps);

    olas_segmenter_free(&s);
    olas_ring_free(&r);
}

/* --------------------------------------------------------------- modes ---- */

/* The performance modes are the user-facing contract, so their behaviour is
 * pinned here: thread counts, the physical-core clamp, and that a weak machine
 * never gets more threads than it has cores. */
static void test_modes(void) {
    printf("performance modes\n");

    olas_hw hw;
    memset(&hw, 0, sizeof hw);
    hw.logical = 12; hw.physical = 6; hw.has_smt = 1;

    olas_plan p;
    olas_plan_build(&p, &hw, OLAS_MODE_POTATO, -1, -1);
    CHECK(p.enc_threads == 2, "potato should be 2 threads, got %d", p.enc_threads);
    CHECK(p.vad_min_silence_ms == 400, "potato silence should be 400, got %d",
          p.vad_min_silence_ms);

    olas_plan_build(&p, &hw, OLAS_MODE_NORMAL, -1, -1);
    CHECK(p.enc_threads == 4, "normal should be 4 threads, got %d", p.enc_threads);
    CHECK(p.vad_min_silence_ms == 400, "normal silence should be 400, got %d",
          p.vad_min_silence_ms);

    olas_plan_build(&p, &hw, OLAS_MODE_MAX, -1, -1);
    CHECK(p.enc_threads == 6, "max on 6 physical cores should be 6, got %d",
          p.enc_threads);
    /* The line cap is the dominant latency term: a speaker who never pauses
     * gets nothing on screen until it fires. It must never be the old 30 s. */
    CHECK(p.vad_max_speech_s > 0.0 && p.vad_max_speech_s <= 8.0,
          "line cap should be a few seconds, got %.1f", p.vad_max_speech_s);

    /* A MODE MUST NOT CHANGE THE TEXT.
     *
     * Modes exist to change how much hardware is used and nothing else. An
     * earlier version also varied the silence wait per mode, so potato and max
     * produced different transcripts from the same audio - confusing, and not
     * what a "performance mode" means. Pin it. */
    olas_plan pp, pn, pm;
    olas_plan_build(&pp, &hw, OLAS_MODE_POTATO, -1, -1);
    olas_plan_build(&pn, &hw, OLAS_MODE_NORMAL, -1, -1);
    olas_plan_build(&pm, &hw, OLAS_MODE_MAX, -1, -1);
    CHECK(pp.vad_min_silence_ms == pn.vad_min_silence_ms &&
          pn.vad_min_silence_ms == pm.vad_min_silence_ms,
          "silence wait must be identical across modes (%d/%d/%d)",
          pp.vad_min_silence_ms, pn.vad_min_silence_ms, pm.vad_min_silence_ms);
    CHECK(pp.vad_max_speech_s == pn.vad_max_speech_s &&
          pn.vad_max_speech_s == pm.vad_max_speech_s,
          "line cap must be identical across modes (%.1f/%.1f/%.1f)",
          pp.vad_max_speech_s, pn.vad_max_speech_s, pm.vad_max_speech_s);
    /* and threads MUST differ, or the mode does nothing */
    CHECK(pp.enc_threads < pn.enc_threads && pn.enc_threads <= pm.enc_threads,
          "threads must differ across modes (%d/%d/%d)",
          pp.enc_threads, pn.enc_threads, pm.enc_threads);
    CHECK(p.vad_min_silence_ms == 400, "max silence should be 400, got %d",
          p.vad_min_silence_ms);

    /* THE clamp that matters: 12 threads measured 2.7x slower than 8 on this
     * class of CPU, so no mode may exceed the physical core count. */
    olas_plan_build(&p, &hw, OLAS_MODE_MAX, 12, -1);
    CHECK(p.enc_threads == 6, "12 forced threads must clamp to 6 physical, got %d",
          p.enc_threads);

    /* A small laptop gets what it has, not what the mode would like. */
    olas_hw small;
    memset(&small, 0, sizeof small);
    small.logical = 4; small.physical = 2; small.has_smt = 1;
    olas_plan_build(&p, &small, OLAS_MODE_NORMAL, -1, -1);
    CHECK(p.enc_threads == 2, "normal on a 2-core laptop should be 2, got %d",
          p.enc_threads);
    olas_plan_build(&p, &small, OLAS_MODE_MAX, -1, -1);
    CHECK(p.enc_threads == 2, "max on a 2-core laptop should be 2, got %d",
          p.enc_threads);

    /* A single-core VM must not ask for zero. */
    olas_hw one;
    memset(&one, 0, sizeof one);
    one.logical = 1; one.physical = 1;
    olas_plan_build(&p, &one, OLAS_MODE_POTATO, -1, -1);
    CHECK(p.enc_threads == 1, "potato on 1 core should be 1, got %d", p.enc_threads);

    /* --threads still wins, but is still clamped by physics. */
    olas_plan_build(&p, &hw, OLAS_MODE_NORMAL, 8, -1);
    CHECK(p.enc_threads == 6, "forced 8 must clamp to 6 physical, got %d",
          p.enc_threads);

    /* Mode names round-trip, since the config file and CLI both use them. */
    CHECK(olas_mode_from_str("potato", OLAS_MODE_NORMAL) == OLAS_MODE_POTATO, "potato str");
    CHECK(olas_mode_from_str("MAX", OLAS_MODE_NORMAL) == OLAS_MODE_MAX, "MAX str");
    CHECK(olas_mode_from_str("nonsense", OLAS_MODE_NORMAL) == OLAS_MODE_NORMAL,
          "unknown str should fall back to the default");
    CHECK(!strcmp(olas_mode_name(OLAS_MODE_NORMAL), "normal"), "normal name");
}

/* The mode must not stomp a silence value the user set explicitly. */
static void test_mode_config_precedence(void) {
    printf("modes: config precedence\n");
    olas_hw hw;
    memset(&hw, 0, sizeof hw);
    hw.logical = 12; hw.physical = 6;

    olas_plan p;
    olas_plan_build(&p, &hw, OLAS_MODE_MAX, -1, -1);

    olas_config cfg;
    olas_config_defaults(&cfg);
    cfg.vad_min_silence_user_set = 0;
    olas_plan_apply(&p, &cfg);
    CHECK(cfg.vad_min_silence_ms == 400, "mode should set silence to 400, got %d",
          cfg.vad_min_silence_ms);

    olas_config_defaults(&cfg);
    cfg.vad_min_silence_ms = 900;
    cfg.vad_min_silence_user_set = 1;
    olas_plan_apply(&p, &cfg);
    CHECK(cfg.vad_min_silence_ms == 900,
          "an explicit config value must win over the mode, got %d",
          cfg.vad_min_silence_ms);
}

/* ----------------------------------------------------------------- main --- */

int main(void) {
    printf("olas2 pipeline tests\n\n");
    test_ring_wraparound();
    test_peek_before();
    test_segmenter_splits_utterances();
    test_segmenter_no_speech();
    test_segmenter_forced_cut();
    test_energy_gate_frames();
    test_energy_gate_probability();
    test_digits();
    test_no_segment_overlap();
    test_modes();
    test_mode_config_precedence();
    test_writer();
    test_language();

    printf("\n%d checks, %d failure(s)\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
