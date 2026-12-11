#include "audio.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

int olas_ring_init(olas_audio_ring *r, size_t capacity_samples) {
    if (!r || capacity_samples == 0) return -1;
    memset(r, 0, sizeof *r);
    r->buf = malloc(capacity_samples * sizeof(int16_t));
    if (!r->buf) return -1;
    r->cap = capacity_samples;
    return 0;
}

void olas_ring_free(olas_audio_ring *r) {
    if (!r) return;
    free(r->buf);
    memset(r, 0, sizeof *r);
}

size_t olas_ring_space(const olas_audio_ring *r) {
    return r ? r->cap - r->len : 0;
}

size_t olas_ring_append(olas_audio_ring *r, const int16_t *samples, size_t n) {
    if (!r || !samples || n == 0 || !r->buf) return 0;

    size_t dropped = 0;
    if (n >= r->cap) {
        /* More audio than the whole ring: keep only the newest cap samples. */
        dropped = r->len + (n - r->cap);
        r->len = 0;
        r->head = 0;
        samples += (n - r->cap);
        n = r->cap;
    } else if (n > olas_ring_space(r)) {
        const size_t need = n - olas_ring_space(r);
        /* Evict `need` of the oldest audio: advance the read pointer. */
        dropped = need;
        r->len -= need;
    }

    /* Write at head, wrapping. r->head is the write cursor; the read cursor is
     * implicitly (head + cap - len) % cap. */
    const size_t tail = (r->head) % r->cap;
    const size_t first = (n < r->cap - tail) ? n : r->cap - tail;
    memcpy(r->buf + tail, samples, first * sizeof(int16_t));
    if (n > first)
        memcpy(r->buf, samples + first, (n - first) * sizeof(int16_t));

    r->head = (r->head + n) % r->cap;
    r->len += n;
    r->dropped_samples += dropped;
    return dropped;
}

size_t olas_ring_peek_before(const olas_audio_ring *r, size_t back,
                             int16_t *dst, size_t n) {
    if (!r || !dst || !r->buf || n == 0) return 0;

    /* Nothing can come from before the oldest sample we still hold. */
    if (back >= r->len) return 0;
    const size_t avail_before = r->len - back;
    const size_t take = (n < avail_before) ? n : avail_before;
    if (take == 0) return 0;

    /* Absolute stream index of the oldest sample is unknown, but the index of
     * the first sample we want is: it sits (back + take) samples before the
     * newest, i.e. (len - back - take) after the oldest. */
    const size_t read = (r->head + r->cap - r->len + (r->len - back - take)) % r->cap;

    /* Write at the END of dst so the caller always gets contiguous audio that
     * ends exactly where it asked. */
    int16_t *out = dst + (n - take);
    const size_t first = (take < r->cap - read) ? take : r->cap - read;
    memcpy(out, r->buf + read, first * sizeof(int16_t));
    if (take > first)
        memcpy(out + first, r->buf, (take - first) * sizeof(int16_t));
    return take;
}

void olas_i16_to_f32(const int16_t *src, float *dst, size_t n) {
    if (!src || !dst) return;
    /* 32768.0f, not 32767: mapping -32768..32767 to -1..1 symmetrically.
     * whisperpipe.c uses 32768.0f and that is correct. */
    const float k = 1.0f / 32768.0f;
    for (size_t i = 0; i < n; ++i) dst[i] = (float)src[i] * k;
}

double olas_rms_i16(const int16_t *src, size_t n) {
    if (!src || n == 0) return 0.0;
    /* Accumulate in double: a 30 s block is 480k samples of up to 32767^2,
     * which overflows float but not double. */
    double acc = 0.0;
    for (size_t i = 0; i < n; ++i) {
        const double v = (double)src[i];
        acc += v * v;
    }
    return sqrt(acc / (double)n);
}
