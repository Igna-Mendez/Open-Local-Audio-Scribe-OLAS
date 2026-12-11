/* capture.h — platform audio capture, output-loopback capture by default.
 *
 * OLAS exists to transcribe what the machine is *playing* (a meeting, a video,
 * an interview) rather than a microphone. On macOS that means recording a
 * loopback device such as BlackHole, because Core Audio exposes no built-in
 * way to tap the system output — which is why this is an interface rather than
 * a handful of Core Audio calls sprinkled through main().
 *
 * Two implementations ship in this (macOS) tree:
 *   capture_mac.m  — Core Audio via miniaudio; live capture
 *   capture_file.c — reads a WAV file; used for tests and for reproducible runs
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

/* Non-zero when the source is a microphone rather than an output loopback.
 *
 * PulseAudio makes this inferable from the name (`.monitor`), but Core Audio
 * does not: "MacBook Pro Microphone" and "BlackHole 2ch" look equally like
 * devices. The macOS backend therefore reports it explicitly so the startup
 * banner can warn when Olas2 is about to transcribe the room.
 * Always 0 for the file backend. */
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

/* NOTE: there is deliberately no PulseAudio backend in this tree.
 *
 * This is the macOS port. The Linux build (olas2-linux) keeps capture_pulse.c
 * and the olas_pulse_t interface; carrying them here would mean shipping 600+
 * lines of code that the macOS build never compiles and cannot test. The
 * capture layer is: Core Audio (capture_mac.m) for live audio, and WAV files
 * (capture_file.c) for deterministic tests. */

#endif /* OLAS2_CAPTURE_H */
