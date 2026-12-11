/* vad.h — speech segmentation around the Silero VAD.
 *
 * Why a segmenter at all, instead of feeding every chunk to the model:
 *
 *  * The single largest CPU saving in this design is not running inference
 *    while nobody is talking. A meeting is mostly silence; OLAS 1.1 pays for
 *    that silence, this does not.
 *  * Parakeet is a transducer over an utterance, not a streaming model, so it
 *    wants real utterance boundaries. Handing it a fixed 3 s window cut
 *    mid-word (what whisperpipe does) is what makes its output worse than a
 *    whole-utterance decode.
 *  * Pre-roll matters: without audio from before the VAD's speech start, the
 *    first phoneme is clipped and the first word vanishes.
 *
 * The segmenter owns no audio. It is handed the ring so it can reach back for
 * pre-roll, which is the only place real history exists. It is pure logic and
 * unit-testable without a model, which is deliberate: the state machine is
 * where the subtle bugs live.
 */
#ifndef OLAS2_VAD_H
#define OLAS2_VAD_H

#include "audio.h"
#include "config.h"

#include <stdint.h>

/* extern "C": keeps symbols unmangled for the Win32 C++ front end. */
#ifdef __cplusplus
extern "C" {
#endif


/* One complete utterance, 16 kHz mono int16. */
typedef struct {
    int16_t *pcm;
    size_t   n;
    double   start_s;      /* offset from session start */
    double   end_s;
    int      forced;       /* cut by vad_max_speech_s, not by silence */
} olas_segment;

typedef enum {
    OLAS_SEG_NONE = 0,
    OLAS_SEG_READY,        /* speech ended naturally */
    OLAS_SEG_FORCED,       /* hit the max duration cap */
} olas_seg_status;

typedef struct {
    float  threshold;          /* speech probability >= this counts as speech */
    int    preroll_samples;
    int    pad_samples;
    int    min_speech_samples;
    int    min_silence_samples;
    size_t max_speech_samples;

    int      in_speech;
    size_t   total_fed;        /* samples fed since session start */
    size_t   seg_start;        /* absolute stream offset of current segment */
    size_t   last_end;         /* absolute stream offset just past the last
                                * emitted segment: pre-roll must never reach
                                * back past this, or the model is fed audio it
                                * already transcribed and repeats it */
    size_t   speech_samples;   /* speech seen in current segment */
    size_t   silence_run;      /* trailing non-speech samples */
    int16_t *acc;
    size_t   acc_cap;
    size_t   acc_len;
} olas_segmenter;

int  olas_segmenter_init(olas_segmenter *s, const olas_config *cfg);
void olas_segmenter_free(olas_segmenter *s);

/* Feed one capture block.
 *
 *   ring         : the live audio ring, already containing this block. Used
 *                  only to fetch pre-roll at a speech onset.
 *   samples, n   : the block that was just appended to the ring
 *   probs        : speech probability per VAD frame covering this block
 *   n_frames     : count of probs
 *   prob_frame_s : duration of one VAD frame in seconds
 *
 * On OLAS_SEG_READY / OLAS_SEG_FORCED the caller owns out->pcm and must
 * olas_segment_free() it.
 */
olas_seg_status olas_segmenter_feed(olas_segmenter *s,
                                    const olas_audio_ring *ring,
                                    const int16_t *samples, size_t n,
                                    const float *probs, int n_frames,
                                    double prob_frame_s,
                                    olas_segment *out);

void olas_segment_free(olas_segment *seg);


#ifdef __cplusplus
}
#endif
#endif /* OLAS2_VAD_H */
