#define _POSIX_C_SOURCE 200809L

#include "sink.h"
#include "lang.h"
#include "util.h"

#include "threads.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* --------------------------------------------------------------- stdout -- */

struct olas_stdout_sink {
    olas_mutex lock;
    int show_ts;
    int show_lang;
    int ts_style;         /* 0 wall clock, 1 audio offset */
    int show_partials;
    int show_latency;
    int partial_open;      /* a partial line is on screen, needs \r */
    double session_start;
};

olas_stdout_sink *olas_stdout_sink_new(int show_ts, int show_lang, int ts_style,
                                       int show_partials, int show_latency) {
    olas_stdout_sink *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    olas_mutex_init(&s->lock);
    s->show_ts = show_ts;
    s->show_lang = show_lang;
    s->ts_style = ts_style;
    s->show_partials = show_partials;
    s->show_latency  = show_latency;
    s->session_start = olas_now_s();
    return s;
}

void olas_stdout_sink_free(olas_stdout_sink *s) {
    if (!s) return;
    olas_mutex_destroy(&s->lock);
    free(s);
}

static void stdout_prefix(olas_stdout_sink *s, const char *lang, char *buf, size_t n) {
    size_t off = 0;
    buf[0] = '\0';
    if (s->show_ts) {
        char ts[16];
        if (s->ts_style == 1) {
            const int64_t secs = (int64_t)(olas_now_s() - s->session_start);
            snprintf(ts, sizeof ts, "%02d:%02d:%02d",
                     (int)(secs / 3600), (int)((secs / 60) % 60), (int)(secs % 60));
        } else {
            olas_wall_hms(ts);
        }
        off += (size_t)snprintf(buf + off, n - off, "[%s] ", ts);
    }
    if (s->show_lang)
        snprintf(buf + off, n - off, "[%s] ", olas_lang_tag(lang));
}

static void stdout_on_line(void *ctx, const char *lang, const char *text) {
    olas_stdout_sink *s = ctx;
    if (!s || !text) return;
    char prefix[64];
    olas_mutex_lock(&s->lock);
    stdout_prefix(s, lang, prefix, sizeof prefix);
    /* Clear any partial line first, otherwise the completed text is appended
     * to the ghost of the partial. */
    if (s->partial_open) { fputc('\r', stdout); s->partial_open = 0; }
    fprintf(stdout, "%s%s\n", prefix, text);
    fflush(stdout);
    olas_mutex_unlock(&s->lock);
}

static void stdout_on_partial(void *ctx, const char *lang, const char *text) {
    olas_stdout_sink *s = ctx;
    if (!s || !text || !s->show_partials) return;
    char prefix[64];
    olas_mutex_lock(&s->lock);
    stdout_prefix(s, lang, prefix, sizeof prefix);
    /* \r + text + \033[K clears the rest of the line. Terminals without ANSI
     * simply show the text twice, which is ugly but never corrupts the
     * transcript file. */
    fprintf(stdout, "\r%s%s\033[K", prefix, text);
    fflush(stdout);
    s->partial_open = 1;
    olas_mutex_unlock(&s->lock);
}

static void stdout_on_status(void *ctx, const char *msg) {
    olas_stdout_sink *s = ctx;
    if (!s || !msg) return;
    olas_mutex_lock(&s->lock);
    if (s->partial_open) { fputc('\r', stdout); s->partial_open = 0; }
    fprintf(stdout, "# %s\n", msg);
    fflush(stdout);
    olas_mutex_unlock(&s->lock);
}

static void stdout_on_latency(void *ctx, int64_t decode_ms, double audio_s, double rtf) {
    olas_stdout_sink *s = ctx;
    if (!s) return;
    /* Diagnostics belong behind -v, not in every run's stderr. */
    if (!s->show_latency) return;
    olas_mutex_lock(&s->lock);
    if (s->partial_open) { fputc('\r', stdout); s->partial_open = 0; }
    /* Latency detail goes to stderr so stdout stays a clean transcript that
     * can be piped into tee/an editor without post-processing. */
    fprintf(stderr, "# decode %lld ms for %.2f s audio (rtf %.2f)\n",
            (long long)decode_ms, audio_s, rtf);
    olas_mutex_unlock(&s->lock);
}

void olas_stdout_sink_vtable(olas_stdout_sink *s, olas_sink *out) {
    if (!s || !out) return;
    memset(out, 0, sizeof *out);
    out->on_line     = stdout_on_line;
    out->on_partial  = stdout_on_partial;
    out->on_status   = stdout_on_status;
    out->on_latency  = stdout_on_latency;
    out->ctx         = s;
}

/* ----------------------------------------------------------------- file -- */

struct olas_file_sink {
    FILE *f;
    int show_ts;
    int show_lang;
    olas_mutex lock;
};

olas_file_sink *olas_file_sink_new(const char *path, int show_ts, int show_lang) {
    if (!path) return NULL;
    FILE *f = fopen(path, "a");
    if (!f) return NULL;
    olas_file_sink *s = calloc(1, sizeof *s);
    if (!s) { fclose(f); return NULL; }
    s->f = f;
    s->show_ts = show_ts;
    s->show_lang = show_lang;
    olas_mutex_init(&s->lock);
    return s;
}

void olas_file_sink_free(olas_file_sink *s) {
    if (!s) return;
    fflush(s->f);
    fclose(s->f);
    olas_mutex_destroy(&s->lock);
    free(s);
}

static void file_on_line(void *ctx, const char *lang, const char *text) {
    olas_file_sink *s = ctx;
    if (!s || !text) return;
    olas_mutex_lock(&s->lock);
    if (s->show_ts) { char ts[16]; olas_wall_hms(ts); fprintf(s->f, "[%s] ", ts); }
    if (s->show_lang) fprintf(s->f, "[%s] ", olas_lang_tag(lang));
    fprintf(s->f, "%s\n", text);
    fflush(s->f);   /* per line: a killed process must not lose the transcript */
    olas_mutex_unlock(&s->lock);
}

void olas_file_sink_vtable(olas_file_sink *s, olas_sink *out) {
    if (!s || !out) return;
    memset(out, 0, sizeof *out);
    out->on_line = file_on_line;
    out->ctx = s;
}

/* -------------------------------------------------------------- fan-out -- */

void olas_fanout_init(olas_fanout *f) {
    if (!f) return;
    memset(f, 0, sizeof *f);
}

int olas_fanout_add(olas_fanout *f, const olas_sink *s) {
    if (!f || !s || f->n >= OLAS_FANOUT_MAX) return -1;
    f->sink[f->n++] = *s;
    return 0;
}

static void fan_on_line(void *ctx, const char *lang, const char *text) {
    olas_fanout *f = ctx;
    for (int i = 0; i < f->n; ++i)
        if (f->sink[i].on_line) f->sink[i].on_line(f->sink[i].ctx, lang, text);
}

static void fan_on_partial(void *ctx, const char *lang, const char *text) {
    olas_fanout *f = ctx;
    for (int i = 0; i < f->n; ++i)
        if (f->sink[i].on_partial) f->sink[i].on_partial(f->sink[i].ctx, lang, text);
}

static void fan_on_status(void *ctx, const char *msg) {
    olas_fanout *f = ctx;
    for (int i = 0; i < f->n; ++i)
        if (f->sink[i].on_status) f->sink[i].on_status(f->sink[i].ctx, msg);
}

static void fan_on_latency(void *ctx, int64_t ms, double audio_s, double rtf) {
    olas_fanout *f = ctx;
    for (int i = 0; i < f->n; ++i)
        if (f->sink[i].on_latency) f->sink[i].on_latency(f->sink[i].ctx, ms, audio_s, rtf);
}

void olas_fanout_vtable(olas_fanout *f, olas_sink *out) {
    if (!f || !out) return;
    memset(out, 0, sizeof *out);
    out->on_line    = fan_on_line;
    out->on_partial = fan_on_partial;
    out->on_status  = fan_on_status;
    out->on_latency = fan_on_latency;
    out->ctx        = f;
}
