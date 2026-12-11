/* capture.h — platform audio capture, system audio by default.
 *
 * OLAS exists to transcribe what the machine is *playing* (a meeting, a video,
 * an interview) rather than a microphone. On PipeWire/PulseAudio that means
 * recording a `.monitor` source. On Windows it means WASAPI loopback of the
 * default render device, which is why this is an interface and not a handful of
 * WASAPI calls sprinkled through main().
 *
 * This header is the port's single description of the CONTRACT. It carries over
 * from the Linux build unchanged except for the two notes marked WINDOWS, so a
 * reader coming from olas2/src/platform/capture.h sees the same four functions
 * and the same three return codes.
 *
 * The contract: capture_read() returns exactly the number of samples asked for
 * and never blocks longer than that chunk (plus one 500 ms grace period, so a
 * dead endpoint surfaces as an error rather than a hang). It never drops audio
 * silently.
 *
 * BACKENDS IN THIS BUILD
 *   capture_wasapi.c   WASAPI loopback (system output) and microphone
 *   capture_file.c     a 16-bit PCM WAV on disk, for --wav and for tests
 *   capture.c          the dispatcher: picks one from the device string
 */
#ifndef OLAS2_CAPTURE_H
#define OLAS2_CAPTURE_H

#include <stddef.h>
#include <stdint.h>

/* C++ consumers (main_win.cpp, win32_ui.cpp) include this header and
 * link against the archive built from C sources. Without this guard every
 * function here gets a C++ mangled name, the linker looks for
 * ?olas_foo@@..., and the plain C symbol in the archive never matches. */
#ifdef __cplusplus
extern "C" {
#endif

typedef struct olas_capture olas_capture;

/* The format capture_file.c exposes, needed by capture.c's dispatcher. The
 * struct itself is private to capture_file.c. */
typedef struct olas_file_capture olas_file_capture;

typedef struct {
    /* NULL / "auto" / "system"  the default output device (loopback)
     * "mic" / "input"           the default capture device      WINDOWS ONLY
     * "file:<path>"             read a WAV                       */
    const char *device;
    int   sample_rate;    /* 16000                                        */
    int   chunk_ms;       /* 20..1000 (default 50)                        */
} olas_capture_cfg;

/* Open the configured source. Handles "file:" device strings itself, so a
 * caller that only ever passes a path still goes through one entry point.
 * Returns NULL with err filled on failure. */
olas_capture *olas_capture_open(const olas_capture_cfg *cfg, char *err, size_t err_sz);

/* Read exactly `samples` int16 mono samples at OLAS_SAMPLE_RATE.
 *   0  success
 *  -1  unrecoverable error: the device failed, or it stalled past the deadline
 *  -2  capture finished (file EOF) or the stream was stopped with samples owed.
 *      The tail is silenced, so the caller's timeline still advances.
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
 * Lets the front ends warn "you are recording the room" on every platform.
 * engine/pipeline.c calls this on all three ports, so every capture.h must
 * declare it and every capture.c must define it. */
int olas_capture_is_input(const olas_capture *c);

/* Device listing: returns non-zero if anything was enumerated, and writes a
 * human-readable, one-line-per-device list into out. */
int olas_capture_list_devices(char *out, size_t out_sz);

/* --- the file backend, used by olas_capture_open and by tests ---------- */

olas_file_capture *olas_capture_open_file(const char *path, int chunk_ms,
                                          char *err, size_t err_sz);
int    olas_capture_file_read(olas_file_capture *c, int16_t *dst, size_t samples,
                              char *err, size_t err_sz);
size_t olas_capture_file_chunk_samples(const olas_file_capture *c);
void   olas_capture_file_close(olas_file_capture *c);


#ifdef __cplusplus
}
#endif

#endif /* OLAS2_CAPTURE_H */
