#include "plan.h"
#include "config.h"
#include "util.h"

#include <stdio.h>
#include <string.h>

/* Thread budget per mode.
 *
 * The caps are chosen so the tiers mean something on a REAL machine, not on the
 * machine they were tuned on:
 *
 *   Potato  2 threads. Runs on a two-core laptop, and on a six-core desktop it
 *           leaves four cores completely free. This is the "I am doing
 *           something else" mode.
 *   Normal  4 threads. Comfortably real-time on any 4-core machine, and on a
 *           6-core box it uses two thirds - which is what the previous default
 *           was, and it is a sane default for people who are gaming or on a
 *           video call while this runs.
 *   Max     Every physical core. Measured fastest (996 ms at 6 threads vs
 *           1200 ms at 4), but it is the whole CPU.
 *
 * Every value is clamped to the physical core count, so Max on a 4-core laptop
 * is 4, and Potato on a 1-core VM is 1.
 */
static int mode_thread_target(olas_mode m, const olas_hw *hw) {
    const int phys = hw->physical > 0 ? hw->physical : 1;
    switch (m) {
        case OLAS_MODE_POTATO: return phys >= 2 ? 2 : 1;
        case OLAS_MODE_MAX:    return phys;
        case OLAS_MODE_NORMAL:
        default:               return phys >= 4 ? 4 : phys;
    }
}

/* How long the VAD waits for silence. Pure latency, and the only other knob
 * with a real effect on how the program feels. Longer waits produce fewer,
 * cleaner lines; shorter waits feel faster and chop sentences on short pauses.
 *
 * Potato errs towards clean lines because a weak machine will be behind anyway
 * and extra fragments make it worse. Max errs towards responsiveness. */
/* Longest a single line may stay open before it is force-cut, in seconds.
 *
 * This is the DOMINANT latency term: someone talking without a pause sees
 * nothing until it fires. It was 30 s, which is why long stretches of speech
 * felt like the program had stopped. */
/* Segmentation is IDENTICAL in every mode.
 *
 * A mode exists to change how much of the machine is used, nothing else. An
 * earlier version also varied these two values per mode, which made potato and
 * max produce visibly different transcripts from the same audio - confusing,
 * and not what a "performance mode" should mean.
 *
 * The values are chosen for latency, since that is the user-facing quality:
 * a line must appear promptly, and splitting a sentence across two lines is
 * acceptable. */
static double mode_max_speech_s(olas_mode m) {
    (void)m;
    /* 5.0 s: was 2.5 s, which force-cut ordinary sentences mid-clause.
     *
     * The cut is unconditional - "if acc_len >= max_speech_samples, emit" -
     * so it lands wherever the timer expires, inside a word if that is where
     * it falls. Two real transcript failures traced to it: "nueve mil
     * novecientos cincuenta y seis" arrived as "9000 nuevecientos 56", and a
     * birthday came out as "cientos 93" because the cut split "novecientos"
     * across two segments and the multiplier was lost with the first half.
     * Numbers and dates are the worst case: they have no internal pause to
     * rescue them, so a mid-phrase cut always destroys them.
     *
     * 5.0 s is a compromise, not a fix: it is short enough that a line still
     * appears during continuous speech, long enough that a spoken sentence
     * fits. Raising it further trades latency for fewer fragments; it is
     * overridable as vad_max_speech_s in olas2.conf without a rebuild. */
    return 5.0;
}

static int mode_silence_ms(olas_mode m) {
    (void)m;
    /* 400 ms: the accuracy end of the trade.
     *
     * Measured on the same clip:
     *   64 ms  -> "Yeah" / "Yes." / "NOT!"   fragmented, wrong
     *  250 ms  -> "Ask" / "NOT!"             mostly right
     *  400 ms  -> "Ask not!"                 right
     *
     * The mechanism is fragment hallucination, not weaker decoding: a short
     * chunk gives the TDT decoder too little context, so it guesses. Longer
     * pauses mean fewer, fuller utterances and better text.
     *
     * Costs about 380 ms of line-close latency, up from ~230 ms at 250 ms.
     * Overridable per-run without a rebuild: vad_min_silence_ms in
     * olas2.conf. Lower it if the delay becomes noticeable. */
    return 400;
}

const char *olas_mode_name(olas_mode m) {
    switch (m) {
        case OLAS_MODE_POTATO: return "potato";
        case OLAS_MODE_MAX:    return "max";
        case OLAS_MODE_NORMAL:
        default:               return "normal";
    }
}

olas_mode olas_mode_from_str(const char *s, olas_mode dflt) {
    if (!s || !*s) return dflt;
    if (olas_str_ieq(s, "potato") || olas_str_ieq(s, "low")) return OLAS_MODE_POTATO;
    if (olas_str_ieq(s, "max") || olas_str_ieq(s, "performance")) return OLAS_MODE_MAX;
    if (olas_str_ieq(s, "normal") || olas_str_ieq(s, "default")) return OLAS_MODE_NORMAL;
    return dflt;
}

void olas_plan_build(olas_plan *p, const olas_hw *hw, olas_mode mode,
                     int force_threads, int force_cores) {
    if (!p || !hw) return;
    memset(p, 0, sizeof *p);

    const int phys = hw->physical > 0 ? hw->physical : 1;
    p->mode = mode;

    int threads = mode_thread_target(mode, hw);
    if (force_threads > 0) threads = force_threads;

    /* Never exceed the physical core count: measured 2.7x SLOWER at 12 threads
     * than at 8 on a 6-core/12-thread part, and never below one. */
    if (threads > phys)   threads = phys;
    if (threads > hw->logical) threads = hw->logical;
    if (threads < 1)      threads = 1;

    p->enc_threads = threads;
    p->dec_threads = threads;   /* the API shares one count */
    p->vad_threads = 1;
    p->vad_min_silence_ms = mode_silence_ms(mode);
    p->vad_max_speech_s   = mode_max_speech_s(mode);

    if (force_cores == 0)      p->affinity_cores = 0;
    else if (force_cores > 0)  p->affinity_cores = force_cores < hw->logical ? force_cores : hw->logical;
    else                       p->affinity_cores = threads;

    snprintf(p->rationale, sizeof p->rationale,
             "mode %s; %d physical / %d logical cores -> %d thread(s) "
             "(%s); silence wait %d ms, line cap %.1f s; affinity %s",
             olas_mode_name(mode), hw->physical, hw->logical, threads,
             (force_threads > 0) ? "forced by --threads" : "from mode",
             p->vad_min_silence_ms, p->vad_max_speech_s,
             p->affinity_cores ? "on" : "off");
}

void olas_plan_apply(const olas_plan *p, olas_config *cfg) {
    if (!p || !cfg) return;
    /* The mode owns how long we wait for silence. The config file can still
     * override it, so only apply when the user has not pinned a value. */
    if (!cfg->vad_min_silence_user_set)
        cfg->vad_min_silence_ms = p->vad_min_silence_ms;
    if (!cfg->vad_max_speech_user_set)
        cfg->vad_max_speech_s = p->vad_max_speech_s;
}

/* Prints the PLAN. The plan is what the MODE would like to run.
 *
 * It is NOT necessarily what the program runs: olas_plan_apply() copies these
 * values into the config only for the fields the user has not pinned, so a
 * value in olas2.conf overrides the one printed here. That caused a real
 * misdiagnosis -- `--diagnose` showed "silence wait 400 ms" while the user's
 * file said 300 and the VAD was genuinely running 300. The caller prints the
 * effective config alongside this now; see olas_plan_print_effective(). */
void olas_plan_print(const olas_plan *p, const olas_hw *hw, FILE *out) {
    if (!p || !out) return;
    (void)hw;
    fprintf(out, "performance plan\n");
    fprintf(out, "  mode            : %s\n", olas_mode_name(p->mode));
    fprintf(out, "  threads         : %d (encoder and joint share one count)\n",
            p->enc_threads);
    fprintf(out, "  vad threads     : %d\n", p->vad_threads);
    fprintf(out, "  silence wait    : %d ms before a line closes\n",
            p->vad_min_silence_ms);
    fprintf(out, "  line cap        : %.1f s of continuous speech\n",
            p->vad_max_speech_s);
    fprintf(out, "  affinity cores  : %d%s\n", p->affinity_cores,
            p->affinity_cores ? "" : " (unpinned)");
    fprintf(out, "  rationale       : %s\n", p->rationale);
}

/* The values the VAD will actually use, after the config file has had its say.
 * Printed straight after olas_plan_print() so the two cannot disagree without
 * the difference being visible. */
void olas_plan_print_effective(const struct olas_config *cfg, FILE *out) {
    if (!cfg || !out) return;
    fprintf(out, "  -> effective    : silence wait %d ms, line cap %.1fs%s%s\n",
            cfg->vad_min_silence_ms, cfg->vad_max_speech_s,
            cfg->vad_min_silence_user_set ? " (silence from config)" : " (silence from mode)",
            cfg->vad_max_speech_user_set ? " (cap from config)" : " (cap from mode)");
    /* Which detector is actually gating the engine. Not derivable from the
     * numbers above, and it is the first thing to check when someone reports
     * "it hears audio but the line breaks are wrong" or "nothing appears":
     * with Silero off there is no pause detection at all, so lines close on
     * the cap instead. Absent from this output until now, which made that
     * indistinguishable from a Silero run in --diagnose. */
    fprintf(out, "  speech detector : %s\n",
            cfg->vad_enabled
                ? "silero vad (vad_enabled = yes)"
                : "energy gate (vad_enabled = no; no pause detection)");
}
