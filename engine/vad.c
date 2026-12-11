#include "vad.h"

#include <stdlib.h>
#include <string.h>

int olas_segmenter_init(olas_segmenter *s, const olas_config *cfg) {
    if (!s || !cfg) return -1;
    memset(s, 0, sizeof *s);

    const double sr = (double)OLAS_SAMPLE_RATE;
    s->threshold           = (float)cfg->vad_threshold;
    s->preroll_samples     = (int)(cfg->preroll_ms * sr / 1000.0);
    s->pad_samples         = (int)(cfg->vad_speech_pad_ms * sr / 1000.0);
    s->min_speech_samples  = (int)(cfg->vad_min_speech_ms * sr / 1000.0);
    s->min_silence_samples = (int)(cfg->vad_min_silence_ms * sr / 1000.0);
    s->max_speech_samples  = (size_t)(cfg->vad_max_speech_s * sr);

    /* Worst case held in memory: max segment + pre-roll + trailing pad. The
     * +0.5 s margin makes the overflow path below genuinely unreachable. */
    s->acc_cap = s->max_speech_samples +
                 (size_t)(s->preroll_samples + s->pad_samples) +
                 OLAS_SAMPLE_RATE / 2;
    s->acc = malloc(s->acc_cap * sizeof(int16_t));
    if (!s->acc) return -1;
    return 0;
}

void olas_segmenter_free(olas_segmenter *s) {
    if (!s) return;
    free(s->acc);
    memset(s, 0, sizeof *s);
}

void olas_segment_free(olas_segment *seg) {
    if (!seg) return;
    free(seg->pcm);
    memset(seg, 0, sizeof *seg);
}

static void acc_append(olas_segmenter *s, const int16_t *p, size_t n) {
    if (s->acc_len + n > s->acc_cap) {
        /* Unreachable by construction; if it fires, the state machine is
         * wrong. Drop the oldest half rather than overflow the buffer. */
        const size_t keep = s->acc_cap / 2;
        if (s->acc_len > keep) {
            memmove(s->acc, s->acc + (s->acc_len - keep), keep * sizeof(int16_t));
            s->acc_len = keep;
        } else {
            return;
        }
    }
    memcpy(s->acc + s->acc_len, p, n * sizeof(int16_t));
    s->acc_len += n;
}

static olas_seg_status emit(olas_segmenter *s, olas_seg_status st, int forced,
                            olas_segment *out) {
    if (!out) {
        s->acc_len = 0;
        s->in_speech = 0;
        s->silence_run = 0;
        s->speech_samples = 0;
        return OLAS_SEG_NONE;
    }

    int16_t *pcm = malloc(s->acc_len * sizeof(int16_t));
    if (!pcm) {
        s->acc_len = 0;
        s->in_speech = 0;
        s->silence_run = 0;
        s->speech_samples = 0;
        return OLAS_SEG_NONE;
    }
    memcpy(pcm, s->acc, s->acc_len * sizeof(int16_t));

    out->pcm     = pcm;
    out->n       = s->acc_len;
    out->start_s = (double)s->seg_start / (double)OLAS_SAMPLE_RATE;
    out->end_s   = out->start_s + (double)out->n / (double)OLAS_SAMPLE_RATE;
    out->forced  = forced;

    /* Remember where this segment ended so the next pre-roll cannot overlap
     * it. See the clamp in olas_segmenter_feed(). */
    s->last_end = s->seg_start + s->acc_len;

    s->acc_len = 0;
    s->in_speech = 0;
    s->silence_run = 0;
    s->speech_samples = 0;
    return st;
}

olas_seg_status olas_segmenter_feed(olas_segmenter *s,
                                    const olas_audio_ring *ring,
                                    const int16_t *samples, size_t n,
                                    const float *probs, int n_frames,
                                    double prob_frame_s,
                                    olas_segment *out) {
    if (!s || !samples || n == 0) return OLAS_SEG_NONE;

    const size_t frame_samples =
        (size_t)(prob_frame_s * (double)OLAS_SAMPLE_RATE + 0.5);
    const size_t eff_frame = frame_samples ? frame_samples : 1;

    size_t pos = 0;
    int f = 0;

    const size_t block_base = s->total_fed;

    /* Consume the block at VAD-frame granularity so speech state changes where
     * the VAD says it does, not once per 50 ms capture chunk. */
    while (pos < n) {
        size_t take = n - pos;
        if (take > eff_frame) take = eff_frame;

        /* Probability for this span. If the VAD produced fewer frames than we
         * expected (start-up, or a rate mismatch), hold the last known value
         * instead of reading out of bounds. */
        float p = 0.0f;
        if (probs && n_frames > 0) {
            p = probs[f < n_frames ? f : (n_frames - 1)];
        }
        const int is_speech = (p >= s->threshold);

        if (is_speech && !s->in_speech) {
            /* Speech onset at `pos` within this block.
             *
             * Pre-roll: the `preroll_samples` of real audio immediately before
             * the onset, taken from the ring. The ring already holds this whole
             * block, so the onset sits (n - pos) samples back from the newest
             * sample. Without this the first phoneme is clipped and the first
             * word of every utterance is lost. */
            s->in_speech = 1;
            s->silence_run = 0;
            s->speech_samples = 0;

            const size_t back = n - pos;
            size_t pre = (size_t)s->preroll_samples;

            /* Pre-roll must never reach back into audio the previous segment
             * already transcribed.
             *
             * Without this clamp the model was fed the tail of the last
             * utterance again, and dutifully transcribed it again - the
             * "muchísimas gracias, muchísimas gracias" duplication. With a
             * short silence wait it is worse: 300 ms of pre-roll can reach back
             * clean across a 400 ms pause and re-emit a whole phrase. */
            {
                const size_t onset_abs = s->total_fed + pos;
                const size_t room = (onset_abs > s->last_end)
                                        ? onset_abs - s->last_end
                                        : 0;
                if (pre > room) pre = room;
            }

            size_t preroll_taken = 0;
            if (ring && pre > 0) {
                int16_t *tmp = malloc(pre * sizeof(int16_t));
                if (tmp) {
                    preroll_taken = olas_ring_peek_before(ring, back, tmp, pre);
                    /* olas_ring_peek_before fills at the END of tmp, so the
                     * valid window starts at tmp + (pre - have). */
                    if (preroll_taken > 0)
                        acc_append(s, tmp + (pre - preroll_taken), preroll_taken);
                    free(tmp);
                }
            }

            /* Session-relative offset of this segment's first sample. The
             * onset is (total_fed + pos); the pre-roll audio really did start
             * earlier, so report where the audio begins, not where the VAD
             * fired. */
            s->seg_start = s->total_fed + pos;
            s->seg_start = (s->seg_start >= preroll_taken) ? s->seg_start - preroll_taken : 0;
        }

        if (is_speech) {
            s->speech_samples += take;
            s->silence_run = 0;
            acc_append(s, samples + pos, take);
        } else if (s->in_speech) {
            s->silence_run += take;
            acc_append(s, samples + pos, take);

            if (s->silence_run >= (size_t)s->min_silence_samples &&
                s->speech_samples >= (size_t)s->min_speech_samples) {
                /* Utterance over. Keep the configured tail pad, discard the
                 * rest of the trailing silence so it is not carried into the
                 * next segment. */
                const size_t keep = (size_t)s->pad_samples < s->silence_run
                                        ? (size_t)s->pad_samples
                                        : s->silence_run;
                const size_t excess = s->silence_run - keep;
                if (excess <= s->acc_len) s->acc_len -= excess;
                s->total_fed = block_base + n;
                return emit(s, OLAS_SEG_READY, 0, out);
            }
        }
        /* Idle silence outside a segment: accumulate nothing. The ring holds
         * the pre-roll, which is exactly why the ring exists. */

        pos += take;
        if ((size_t)f * eff_frame + eff_frame <= pos) ++f;

        if (s->in_speech && s->acc_len >= s->max_speech_samples) {
            s->total_fed = block_base + n;
            return emit(s, OLAS_SEG_FORCED, 1, out);
        }
    }

    s->total_fed = block_base + n;
    return OLAS_SEG_NONE;
}
