/* capture.h — platform audio capture, monitor-source capture by default.
 *
 * OLAS exists to transcribe what the machine is *playing* (a meeting, a video,
 * an interview) rather than a microphone. On PipeWire/PulseAudio that means
 * recording a `.monitor` source. On Windows it means WASAPI loopback of the
 * default render device — which is why this is an interface, not a handful of
 * PulseAudio calls sprinkled through main().
 *
 * Two implementations ship:
 *   capture_pulse.c — Linux, PulseAudio/PipeWire (needs libpulse dev headers)
 *   capture_file.c  — reads a WAV file; used for tests and for building on
 *                     machines without PulseAudio headers
 *
 * The contract: capture_read() returns one chunk and never blocks longer than
 * that chunk. It never drops audio silently.
 */
#ifndef OLAS2_CAPTURE_H
#define OLAS2_CAPTURE_H

#include <stddef.h>
#include <stdint.h>

typedef struct olas_capture olas_capture;

typedef struct {
    const char *device;   /* NULL/"auto" = default sink monitor;
                           * "file:<path>" = read a WAV                       */
    int   sample_rate;    /* 16000                                               */
    int   chunk_ms;       /* 20..1000 (default 50)                               */
} olas_capture_cfg;

/* Open the configured source. Handles "file:" device strings itself. */
olas_capture *olas_capture_open(const olas_capture_cfg *cfg, char *err, size_t err_sz);

/* Read exactly `samples` int16 mono samples.
 *   0  success
 *  -1  unrecoverable error (err filled)
 *  -2  capture finished (file EOF) or interrupted by a signal
 */
int olas_capture_read(olas_capture *c, int16_t *dst, size_t samples,
                      char *err, size_t err_sz);

size_t olas_capture_chunk_samples(const olas_capture *c);
void   olas_capture_close(olas_capture *c);

/* Name of the source actually being recorded, for the startup banner.
 *
 * This exists because "it works but records the wrong thing" is the single
 * worst failure mode for a monitor-capture app, and it is invisible unless the
 * chosen source is printed. Returns an empty string if unknown. */
const char *olas_capture_source_name(const olas_capture *c);

/* Non-zero when the source is a microphone rather than an output monitor.
 * Lets the front ends warn "you are recording the room" on every platform. */
int olas_capture_is_input(const olas_capture *c);

/* Device listing: returns count, writes a human-readable list into out. */
int olas_capture_list_devices(char *out, size_t out_sz);

/* --- backends, used by olas_capture_open and by tests ------------------ */
olas_capture *olas_capture_open_file(const char *path, int chunk_ms,
                                     char *err, size_t err_sz);
int    olas_capture_file_read(olas_capture *c, int16_t *dst, size_t samples,
                              char *err, size_t err_sz);
size_t olas_capture_file_chunk_samples(const olas_capture *c);
void   olas_capture_file_close(olas_capture *c);

#if OLAS2_WITH_PULSE
/* The PulseAudio backend keeps its own opaque state; olas_capture (below) is
 * the dispatcher that owns it. These signatures use a distinct type on purpose
 * so the two can never be confused. */
typedef struct olas_pulse_capture olas_pulse_t;

/* Backend hooks used by olas_capture_source_name() / _is_input(). */
const char *olas_capture_pulse_source_name(const olas_pulse_t *p);
int         olas_capture_pulse_is_input(const olas_pulse_t *p);

int    olas_capture_list_devices_pulse(char *out, size_t out_sz);
olas_pulse_t *olas_capture_open_pulse(const olas_capture_cfg *cfg,
                                      char *err, size_t err_sz);
int    olas_capture_pulse_read(olas_pulse_t *p, int16_t *dst, size_t samples,
                               char *err, size_t err_sz);
size_t olas_capture_pulse_chunk_samples(const olas_pulse_t *p);
void   olas_capture_pulse_close(olas_pulse_t *p);
#endif

#endif /* OLAS2_CAPTURE_H */
