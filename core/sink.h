/* sink.h — where transcript lines go.
 *
 * One interface, several implementations, so the engine never knows whether
 * its output is going to stdout, a log file, or a GTK text buffer. This is the
 * same idea as Olas-Win's transcript_sink.h, which was the right call there
 * and ports to both platforms unchanged.
 *
 * All callbacks are invoked from the engine's worker thread, never the UI
 * thread. A UI implementation must marshal to its own thread; the GTK sink in
 * ui_gtk.c uses g_idle_add for exactly that reason.
 */
#ifndef OLAS2_SINK_H
#define OLAS2_SINK_H

#include <stdint.h>

/* extern "C": keeps symbols unmangled for the Win32 C++ front end. */
#ifdef __cplusplus
extern "C" {
#endif


typedef struct {
    /* A finished line. lang is the canonical 2-letter code ("es"). */
    void (*on_line)(void *ctx, const char *lang, const char *text);

    /* In-progress text for a line that has not been finalised. Implementations
     * may replace the previous partial. May be NULL (partials disabled). */
    void (*on_partial)(void *ctx, const char *lang, const char *text);

    /* Non-fatal problem worth telling the user about (a dropped segment, a
     * decode failure). May be NULL. */
    void (*on_status)(void *ctx, const char *msg);

    /* Per-line latency in ms, for the debug log. May be NULL. */
    void (*on_latency)(void *ctx, int64_t decode_ms, double audio_s, double rtf);

    void *ctx;
} olas_sink;

/* ---- stdout sink: the CLI default. Thread-safe via an internal mutex. ---- */
typedef struct olas_stdout_sink olas_stdout_sink;

olas_stdout_sink *olas_stdout_sink_new(int show_ts, int show_lang, int ts_style,
                                       int show_partials, int show_latency);
void olas_stdout_sink_free(olas_stdout_sink *s);
void olas_stdout_sink_vtable(olas_stdout_sink *s, olas_sink *out);

/* ---- file sink: appends "[tag] text" lines, flushed per line. ------------ */
typedef struct olas_file_sink olas_file_sink;

olas_file_sink *olas_file_sink_new(const char *path, int show_ts, int show_lang);
void olas_file_sink_free(olas_file_sink *s);
void olas_file_sink_vtable(olas_file_sink *s, olas_sink *out);

/* ---- fan-out: forward one event to N sinks in order. --------------------- */
#define OLAS_FANOUT_MAX 4
typedef struct {
    olas_sink sink[OLAS_FANOUT_MAX];
    int n;
} olas_fanout;

void olas_fanout_init(olas_fanout *f);
int  olas_fanout_add(olas_fanout *f, const olas_sink *s);
void olas_fanout_vtable(olas_fanout *f, olas_sink *out);


#ifdef __cplusplus
}
#endif
#endif /* OLAS2_SINK_H */
