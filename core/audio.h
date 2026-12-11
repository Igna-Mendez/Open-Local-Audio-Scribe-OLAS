/* audio.h — the sample buffer shared between capture and the segmenter.
 *
 * Two lessons from the existing code feed into this design:
 *
 *  1. whisperpipe.c races on its PCM buffer: the worker trims and converts
 *     `g_pcm` while `pa_simple_read` is overwriting it. The mutex there guards
 *     only the flags. So here the buffer is owned by ONE thread at a time and
 *     is handed over explicitly; there is no shared read.
 *
 *  2. OLAS's queue is deliberately lossless and non-blocking, because blocking
 *     the producer stalls PulseAudio for the whole process. That property is
 *     preserved: appends never block, and when the buffer is full the OLDEST
 *     audio is dropped only as a memory guard, counted, and reported — never
 *     silently.
 *
 * The struct is a fixed-capacity circular buffer in int16 (capture's native
 * format, 16 kHz mono). No allocation after init.
 */
#ifndef OLAS2_AUDIO_H
#define OLAS2_AUDIO_H

#include <stddef.h>
#include <stdint.h>

/* extern "C": keeps symbols unmangled for the Win32 C++ front end. */
#ifdef __cplusplus
extern "C" {
#endif


#define OLAS_SAMPLE_RATE 16000

typedef struct {
    int16_t *buf;
    size_t   cap;        /* in samples */
    size_t   head;       /* write index */
    size_t   len;        /* samples currently held */
    /* Diagnostics. Appends that had to drop audio. A non-zero value here means
     * the consumer is falling behind, which the UI surfaces. */
    uint64_t dropped_samples;
} olas_audio_ring;

int  olas_ring_init(olas_audio_ring *r, size_t capacity_samples);
void olas_ring_free(olas_audio_ring *r);

/* Append. Never blocks. Drops oldest if needed. Returns samples dropped. */
size_t olas_ring_append(olas_audio_ring *r, const int16_t *samples, size_t n);

/* Copy the window that ENDS `back` samples before the newest sample, into dst.
 *
 * This is the primitive pre-roll needs: at a speech onset detected `back`
 * samples ago, we want the `n` samples immediately preceding it. Clamped to
 * the ring's contents and to its start. Returns number of samples copied,
 * written at the END of dst so the caller gets contiguous audio ending where
 * it asked; i.e. dst is filled at offset (n - returned).
 *
 * Returns 0 when there is nothing before that point. */
size_t olas_ring_peek_before(const olas_audio_ring *r, size_t back,
                             int16_t *dst, size_t n);

/* Free space in samples. */
size_t olas_ring_space(const olas_audio_ring *r);

/* --- format conversion ------------------------------------------------ */

/* int16 -> float [-1,1]. dst must hold n floats. */
void olas_i16_to_f32(const int16_t *src, float *dst, size_t n);

/* Root-mean-square of an int16 block, in the same units as the samples
 * (0..32767). This is the same metric OLAS 1.1 and whisperpipe use for their
 * energy gates, so the thresholds carry over. */
double olas_rms_i16(const int16_t *src, size_t n);


#ifdef __cplusplus
}
#endif
#endif /* OLAS2_AUDIO_H */
