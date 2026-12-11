/* pipeline.h — capture -> VAD -> engine -> sink, shared by CLI and UI.
 *
 * Both front ends run exactly this, so segmentation, threading and queue
 * behaviour cannot differ between the terminal and the window. The front ends
 * own only their sink and their stop flag.
 */
#ifndef OLAS2_PIPELINE_H
#define OLAS2_PIPELINE_H

#include "config.h"
#include "engine.h"
#include "sink.h"

#include <stddef.h>
#include <stdint.h>

/* extern "C": keeps symbols unmangled for the Win32 C++ front end. */
#ifdef __cplusplus
extern "C" {
#endif


typedef struct pipeline pipeline;

typedef struct {
    const olas_config     *cfg;
    const olas_engine_ops *ops;
    const olas_engine_cfg *ecfg;

    const char *device;       /* NULL/"auto" = default sink monitor;
                               * "file:<path>" = WAV                       */
    const char *vad_model;    /* NULL or filename; missing file => energy gate */
    int         chunk_ms;

    olas_sink   sink;         /* destinations; copied by reference                */
    volatile int *stop;       /* set non-zero to finish                           */
    int         verbose;
} pipeline_cfg;

typedef struct {
    uint64_t lines;
    uint64_t errors;
    uint64_t dropped_utterances;
    uint64_t ring_dropped_samples;
} pipeline_stats;

/* Open capture, the VAD model and the engine. Returns 0, or -1 with err set.
 * Opening does not start decoding. */
int pipeline_create(pipeline **out, const pipeline_cfg *cfg, char *err, size_t err_sz);

/* Replace the sink after creation (the UI builds it after the window exists). */
void pipeline_set_sink(pipeline *p, const olas_sink *sink);

/* Run capture until *stop is set or capture ends. Blocking; call it on a
 * worker thread. Returns 0 on a clean stop, -1 on a capture error. */
int pipeline_run(pipeline *p, char *err, size_t err_sz);

/* Ask pipeline_run to finish. Safe from any thread. */
void pipeline_stop(pipeline *p);

/* True once pipeline_run has returned. The UI uses this to wait for the worker
 * to leave the capture loop before rebuilding a pipeline on the same thread. */
int pipeline_is_running(const pipeline *p);

/* Name of the source actually being recorded. Printed at startup so
 * "works but records the wrong device" is impossible to miss. */
const char *pipeline_capture_source(const pipeline *p);

/* Non-zero when the capture device is a microphone rather than an output
 * loopback. macOS-only concept: PulseAudio names make this obvious (`.monitor`)
 * but Core Audio names do not, so the front ends ask instead of guessing. */
int pipeline_capture_is_input(const pipeline *p);

void pipeline_get_stats(const pipeline *p, pipeline_stats *out);
void pipeline_destroy(pipeline *p);


#ifdef __cplusplus
}
#endif
#endif /* OLAS2_PIPELINE_H */
