/* plan.h — turn a hardware probe into a thread count and a performance mode.
 *
 * CPU ONLY. Parakeet TDT 0.6B v3 q8_0 runs at RTF 0.10-0.15 on four cores — an
 * accelerator could only shorten a delay nobody can perceive.
 *
 * A mode changes exactly two things, because only two have a measured effect:
 *
 *   1. thread count. Same 11 s of audio, three runs each, Ryzen 5 5600X:
 *
 *          threads :   2      4      6      8     10     12
 *          ms      : 2111   1200    996    976   1273   2667
 *
 *      It scales to the physical core count then collapses: 12 threads is 2.7x
 *      WORSE than 8, because SMT siblings fight for the same units. So no mode
 *      exceeds the physical core count.
 *
 *   2. how long the VAD waits for silence before closing a line — pure added
 *      latency, since a line cannot appear until the pause has been heard.
 */

#ifndef OLAS2_PLAN_H
#define OLAS2_PLAN_H

#include "probe.h"

/* extern "C": keeps symbols unmangled for the Win32 C++ front end. */
#ifdef __cplusplus
extern "C" {
#endif


typedef enum {
    /* Low-end laptop, or a machine doing something else. Two threads. */
    OLAS_MODE_POTATO = 0,
    /* Default. Four threads: enough to be comfortably real-time on any 4-core
     * machine, while leaving half a 6-core box free for a game or a call. */
    OLAS_MODE_NORMAL = 1,
    /* Spare the CPU. Every physical core, and a shorter silence wait. */
    OLAS_MODE_MAX = 2,
} olas_mode;

typedef struct {
    olas_mode mode;

    /* CPU threads. Parakeet's API has a single n_threads for encoder and joint
     * step alike, so this is the number that matters; the encoder is
     * essentially all of the work. */
    int enc_threads;
    int dec_threads;

    /* VAD threads. Always 1: the model is tiny and giving it more only makes it
     * contend with the decoder for cache. */
    int vad_threads;

    /* Silence the VAD must hear before it closes a line, in milliseconds. */
    int vad_min_silence_ms;

    /* Longest a line may stay open, in seconds. The dominant latency term. */
    double vad_max_speech_s;

    /* Affinity budget for the whole process. 0 = do not pin. */
    int affinity_cores;

    /* Why these numbers, for --diagnose so the decision stays auditable. */
    char rationale[448];
} olas_plan;

/* Build a plan from the probe and the requested mode.
 *
 * force_threads : >0 overrides the mode's thread budget, <=0 uses the mode
 * force_cores   : 0 disables pinning, >0 caps the budget, <0 follows the mode
 *
 * The thread count is always clamped to the physical core count, so "Max" on a
 * 4-core laptop is 4 threads, not 12.
 */
void olas_plan_build(olas_plan *plan, const olas_hw *hw, olas_mode mode,
                     int force_threads, int force_cores);

const char   *olas_mode_name(olas_mode m);
olas_mode     olas_mode_from_str(const char *s, olas_mode dflt);

/* Applies the plan's mode-derived defaults onto a config. Called once, before
 * the pipeline opens, so the VAD uses the mode's silence threshold. An explicit
 * value in the config file always wins, which is why this only overwrites
 * fields the user has not set. */
struct olas_config;
void olas_plan_apply(const olas_plan *plan, struct olas_config *cfg);

void olas_plan_print(const olas_plan *plan, const olas_hw *hw, FILE *out);

/* The values actually in force after the config file has overridden the mode
 * defaults. Print this next to olas_plan_print(): the plan alone is what the
 * MODE wanted, not what runs. */
void olas_plan_print_effective(const struct olas_config *cfg, FILE *out);


#ifdef __cplusplus
}
#endif
#endif /* OLAS2_PLAN_H */
