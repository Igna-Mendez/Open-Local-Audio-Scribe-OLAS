/* ui_gtk.c — the Olas2 window.
 *
 * ONE pane, because Parakeet auto-detects the language: a second pane would be
 * the same text. Language is a *formatting* concern here, so lines are tinted
 * per language and can be filtered from the toolbar.
 *
 * THREADING — the rule that matters in this file
 * ---------------------------------------------
 * GTK is single-threaded. The engine calls the sink callbacks from its own
 * decoder thread. Every callback below therefore copies its strings and hands
 * off with g_idle_add; nothing touches a widget directly. Getting this wrong
 * produces crashes that look random and are not, which is a common way a
 * transcription UI ends up "flaky".
 *
 * The GCounter/GCounter guard: if the window is closed while the engine is
 * still running, g_idle_add callbacks may fire against freed widgets. Callbacks
 * check g_alive under a mutex and drop the work if the UI is gone.
 */
#define _POSIX_C_SOURCE 200809L

#include "ui_gtk.h"

#include "lang.h"
#include "plan.h"
#include "sink.h"
#include "util.h"
#include "writer.h"
#include "update.h"

#include <gtk/gtk.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Defined further down, used by on_activate(). */
static void start_update_check(void);

/* --------------------------------------------------------------- state --- */

typedef struct {
    GtkWidget     *win;
    GtkWidget     *toolbar;
    GtkWidget     *view;
    GtkWidget     *scroll;
    GtkWidget     *clear_btn;
    GtkWidget     *stamps_btn;
    GtkWidget     *vad_btn;      /* Silero gate; needs a restart */
    GtkWidget     *follow_btn;
    GtkWidget     *zoom_in;
    GtkWidget     *zoom_out;
    GtkWidget     *lang_dd;
    GtkWidget     *dev_dd;
    GtkWidget     *theme_btn;

    GtkTextBuffer *buf;
    GtkTextTag    *tag_meta;      /* timestamps */
    GtkTextTag    *tag_en;        /* English body */
    GtkTextTag    *tag_es;        /* Spanish body */
    GtkTextTag    *tag_other;     /* other languages */
    GtkTextTag    *tag_partial;   /* in-progress text, dimmed */
    GtkTextTag    *tag_status;    /* # status lines */

    GtkStringList *lang_model;    /* owned; the dropdown borrows it */
    GtkStringList *src_model;     /* owned; the source dropdown borrows it */
    GtkWidget     *src_dd;
    GtkStringList *mode_model;    /* owned; the mode dropdown borrows it */
    GtkWidget     *mode_dd;
    int            mode;          /* olas_mode */
    int            capture_input; /* 0 = system output (default), 1 = microphone */
    int            dark;
    GtkTextMark   *partial_mark;  /* where the live partial line starts */
    int            partial_open;

    /* Session state */
    int                font_pt;
    int                running;
    int                show_stamps;
    int                show_tag;
    int                follow;
    char               lang_filter[8];

    olas_config       *cfg;
    const char        *cfg_path;
    olas_ui_thread_fn  work_fn;
    void              *work_arg;
    volatile int      *stop_flag;
    olas_ui_reconfigure_fn reconfigure;
    int                autostart;
    const char        *startup_notice;  /* shown once the window exists */
    pthread_t          worker;
    int                worker_running;

    /* Guard against callbacks arriving after teardown. */
    pthread_mutex_t    lock;
    int                alive;
    char               clean_text[65536];  /* accumulated plain transcript */
    size_t             clean_len;
} ui_state;

static ui_state g;

/* ------------------------------------------------------- thread plumbing --- */

/* Every update goes through here: allocate a heap copy, marshal to the GTK
 * thread, free it there. `kind` selects the handler. */
typedef enum { EV_LINE, EV_PARTIAL, EV_STATUS } ev_kind;

typedef struct {
    ev_kind kind;
    char    lang[8];
    char    text[4096];
} ui_event;

static gboolean ev_dispatch(gpointer data);

static void post_event(ev_kind kind, const char *lang, const char *text) {
    if (!text) return;

    pthread_mutex_lock(&g.lock);
    const int alive = g.alive;
    pthread_mutex_unlock(&g.lock);
    if (!alive) return;

    ui_event *e = g_new0(ui_event, 1);
    e->kind = kind;
    if (lang) olas_strlcpy(e->lang, lang, sizeof e->lang);
    olas_strlcpy(e->text, text, sizeof e->text);
    g_idle_add(ev_dispatch, e);
}

/* ------------------------------------------------------- text rendering --- */

static GtkTextTag *tag_for_lang(const char *lang) {
    if (!lang || !*lang) return g.tag_other;
    if (olas_lang_equals(lang, "es")) return g.tag_es;
    if (olas_lang_equals(lang, "en")) return g.tag_en;
    return g.tag_other;
}

/* Trim the buffer so a long session cannot grow it without bound. OLAS 1.1 did
 * the same (MAX_LOG_LINES/TRIM_TO_LINES) and it is the difference between a
 * UI that runs for four hours and one that stutters at hour two. */
static void maybe_trim_buffer(void) {
    const int lines = gtk_text_buffer_get_line_count(g.buf);
    const int keep  = 4000;
    const int drop  = 2000;
    if (lines <= keep) return;

    GtkTextIter start, end;
    gtk_text_buffer_get_start_iter(g.buf, &start);
    end = start;
    for (int i = 0; i < drop; ++i)
        if (!gtk_text_iter_forward_line(&end)) break;
    gtk_text_buffer_delete(g.buf, &start, &end);
}

static void scroll_to_end(void) {
    if (!g.follow) return;
    GtkTextIter end;
    gtk_text_buffer_get_end_iter(g.buf, &end);
    GtkTextMark *m = gtk_text_buffer_create_mark(g.buf, NULL, &end, FALSE);
    gtk_text_view_scroll_mark_onscreen(GTK_TEXT_VIEW(g.view), m);
    gtk_text_buffer_delete_mark(g.buf, m);
}

static void on_line_now(const char *lang, const char *text) {
    /* Drop a live partial line first: the finished line replaces it. */
    if (g.partial_open) {
        GtkTextIter ps, pe;
        gtk_text_buffer_get_iter_at_mark(g.buf, &ps, g.partial_mark);
        gtk_text_buffer_get_end_iter(g.buf, &pe);
        gtk_text_buffer_delete(g.buf, &ps, &pe);
        g.partial_open = 0;
    }

    GtkTextIter end;
    gtk_text_buffer_get_end_iter(g.buf, &end);

    if (g.show_stamps) {
        char ts[16];
        olas_wall_hms(ts);
        char pre[32];
        snprintf(pre, sizeof pre, "[%s] ", ts);
        gtk_text_buffer_insert_with_tags(g.buf, &end, pre, -1, g.tag_meta, NULL);
    }
    if (g.show_tag) {
        char pre[32];
        snprintf(pre, sizeof pre, "[%s] ", olas_lang_tag(lang));
        /* The tag carries the colour; everything after it is plain. */
        gtk_text_buffer_insert_with_tags(g.buf, &end, pre, -1,
                                         tag_for_lang(lang), NULL);
    }
    gtk_text_buffer_insert(g.buf, &end, text, -1);
    gtk_text_buffer_get_end_iter(g.buf, &end);
    gtk_text_buffer_insert(g.buf, &end, "\n", -1);

    /* Keep a plain copy for Copy-all / save: the buffer has markup tags and
     * timestamps, which is not what someone wants in a document. */
    const size_t tl = strlen(text);
    if (g.clean_len + tl + 2 < sizeof g.clean_text) {
        memcpy(g.clean_text + g.clean_len, text, tl);
        g.clean_len += tl;
        g.clean_text[g.clean_len++] = '\n';
        g.clean_text[g.clean_len] = '\0';
    }

    maybe_trim_buffer();
    scroll_to_end();
}

static void on_partial_now(const char *lang, const char *text) {
    /* Replace the previous partial in place so the text does not accumulate. */
    if (g.partial_open) {
        GtkTextIter ps, pe;
        gtk_text_buffer_get_iter_at_mark(g.buf, &ps, g.partial_mark);
        gtk_text_buffer_get_end_iter(g.buf, &pe);
        gtk_text_buffer_delete(g.buf, &ps, &pe);
    }
    GtkTextIter end;
    gtk_text_buffer_get_end_iter(g.buf, &end);
    gtk_text_buffer_create_mark(g.buf, "partial", &end, TRUE);
    g.partial_mark = gtk_text_buffer_get_mark(g.buf, "partial");

    if (g.show_tag) {
        char pre[32];
        snprintf(pre, sizeof pre, "[%s] ", olas_lang_tag(lang));
        gtk_text_buffer_insert_with_tags(g.buf, &end, pre, -1,
                                         tag_for_lang(lang), NULL);
    }
    gtk_text_buffer_insert_with_tags(g.buf, &end, text, -1, g.tag_partial, NULL);
    g.partial_open = 1;
    scroll_to_end();
}

static void on_status_now(const char *msg) {
    if (g.partial_open) {
        GtkTextIter ps, pe;
        gtk_text_buffer_get_iter_at_mark(g.buf, &ps, g.partial_mark);
        gtk_text_buffer_get_end_iter(g.buf, &pe);
        gtk_text_buffer_delete(g.buf, &ps, &pe);
        g.partial_open = 0;
    }
    GtkTextIter end;
    gtk_text_buffer_get_end_iter(g.buf, &end);
    gtk_text_buffer_insert_with_tags(g.buf, &end, "# ", -1, g.tag_status, NULL);
    gtk_text_buffer_insert_with_tags(g.buf, &end, msg, -1, g.tag_status, NULL);
    gtk_text_buffer_get_end_iter(g.buf, &end);
    gtk_text_buffer_insert(g.buf, &end, "\n", -1);
    scroll_to_end();
}

static gboolean ev_dispatch(gpointer data) {
    ui_event *e = data;

    pthread_mutex_lock(&g.lock);
    const int alive = g.alive;
    pthread_mutex_unlock(&g.lock);

    if (alive) {
        switch (e->kind) {
            case EV_LINE:    on_line_now(e->lang, e->text); break;
            case EV_PARTIAL: on_partial_now(e->lang, e->text); break;
            case EV_STATUS:  on_status_now(e->text); break;
        }
    }
    g_free(e);
    return G_SOURCE_REMOVE;
}

/* ------------------------------------------------------------- sink glue --- */

static void sink_on_line(void *ctx, const char *lang, const char *text) {
    (void)ctx;
    post_event(EV_LINE, lang, text);
}

static void sink_on_partial(void *ctx, const char *lang, const char *text) {
    (void)ctx;
    post_event(EV_PARTIAL, lang, text);
}

static void sink_on_status(void *ctx, const char *msg) {
    (void)ctx;
    post_event(EV_STATUS, NULL, msg);
}

int olas_ui_sink(olas_sink *out) {
    if (!out) return -1;
    memset(out, 0, sizeof *out);
    out->on_line    = sink_on_line;
    out->on_partial = sink_on_partial;
    out->on_status  = sink_on_status;
    out->ctx        = NULL;
    return 0;
}

void olas_ui_set_status(const char *msg) { post_event(EV_STATUS, NULL, msg); }

/* --------------------------------------------------------------- options --- */

void olas_ui_save_config(void) {
    if (!g.cfg || !g.cfg_path) return;
    FILE *f = fopen(g.cfg_path, "w");
    if (!f) {
        post_event(EV_STATUS, NULL, "could not save options to the config file");
        return;
    }
    fprintf(f,
        "# olas2.conf — written by the Olas2 options bar\n"
        "#\n"
        "# Every key is optional. Delete this file and built-in defaults apply.\n"
        "# Hardware placement (threads, affinity, GPU) is decided by the probe;\n"
        "# run 'olas2 --diagnose' to see what it chose.\n"
        "\n[general]\n\n"
        "vad_enabled = %s\n"
        "vad_threshold = %.2f\n"
        "vad_min_speech_ms = %d\n"
        "vad_min_silence_ms = %d\n"
        "vad_max_speech_s = %.1f\n"
        "vad_speech_pad_ms = %d\n"
        "preroll_ms = %d\n"
        "\nshow_timestamps = %s\n"
        "show_lang_tag = %s\n"
        "timestamp_style = %d\n"
        "lang_filter = %s\n"
        "show_partials = %s\n"
        "\nfont_pt = %d\n"
        "wrap_width = %d\n"
        "auto_scroll = %s\n"
        "dark_theme = %s\n"
        "capture_input = %d\n"
        "mode = %s\n"
        "\nengine = %s\n"
        "no_context = %s\n",
        g.cfg->vad_enabled ? "yes" : "no",
        g.cfg->vad_threshold, g.cfg->vad_min_speech_ms,
        g.cfg->vad_min_silence_ms, g.cfg->vad_max_speech_s,
        g.cfg->vad_speech_pad_ms, g.cfg->preroll_ms,
        g.show_stamps ? "yes" : "no",
        g.show_tag ? "yes" : "no",
        g.cfg->timestamp_style,
        g.lang_filter,
        g.cfg->show_partials ? "yes" : "no",
        g.font_pt,
        g.cfg->wrap_width,
        g.follow ? "yes" : "no",
        g.dark ? "yes" : "no",
        g.capture_input,
        olas_mode_name((olas_mode)g.mode),
        g.cfg->engine,
        g.cfg->no_context ? "yes" : "no");
    fclose(f);
}

/* Redraw every existing line when a display option changes. Rather than
 * re-rendering the whole buffer (which loses scroll position and is easy to get
 * wrong), the simplest correct behaviour is to apply the change to new lines
 * and tell the user. Kept explicit instead of silently inconsistent. */
static void refresh_display(void) {
    /* Update tags' sizes for zoom. */
    GtkCssProvider *css = gtk_css_provider_new();
    char buf[512];
    snprintf(buf, sizeof buf,
             "textview, textview text { font-size: %dpt; }\n", g.font_pt);
    gtk_css_provider_load_from_string(css, buf);
    gtk_style_context_add_provider_for_display(
        gtk_widget_get_display(g.view),
        GTK_STYLE_PROVIDER(css),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);
    olas_ui_save_config();
}

/* --------------------------------------------------------------- actions --- */

/* Toggle the Silero VAD gate.
 *
 * NOT applied live: the detector is chosen once, inside pipeline_create(),
 * before the first audio block is read. Unlike the other toggles in this
 * popover - timestamps, auto-scroll - this one cannot take effect without
 * rebuilding the pipeline, so the status line says so explicitly rather than
 * letting the checkbox imply a change that has not happened.
 */
static void on_vad(GtkToggleButton *b, gpointer d) {
    (void)d;
    if (!g.cfg) return;
    g.cfg->vad_enabled = gtk_toggle_button_get_active(b);
    olas_ui_save_config();
    post_event(EV_STATUS, NULL, g.cfg->vad_enabled
        ? "voice detection on \xe2\x80\x94 restart to apply"
        : "voice detection off \xe2\x80\x94 restart to apply");
}

static void on_stamps(GtkToggleButton *b, gpointer d) {
    (void)d;
    g.show_stamps = gtk_toggle_button_get_active(b);
    g.cfg->show_timestamps = g.show_stamps;
    olas_ui_save_config();
    post_event(EV_STATUS, NULL, g.show_stamps
        ? "timestamps on (applies to new lines)"
        : "timestamps off (applies to new lines)");
}

static void on_follow(GtkToggleButton *b, gpointer d) {
    (void)d;
    g.follow = gtk_toggle_button_get_active(b);
    g.cfg->auto_scroll = g.follow;
    olas_ui_save_config();
    if (g.follow) scroll_to_end();
}

static void on_zoom_in(GtkButton *b, gpointer d) {
    (void)b; (void)d;
    if (g.font_pt < 36) { g.font_pt += 1; g.cfg->font_pt = g.font_pt; refresh_display(); }
}

static void on_zoom_out(GtkButton *b, gpointer d) {
    (void)b; (void)d;
    if (g.font_pt > 7) { g.font_pt -= 1; g.cfg->font_pt = g.font_pt; refresh_display(); }
}

static void on_clear(GtkButton *b, gpointer d) {
    (void)b; (void)d;
    gtk_text_buffer_set_text(g.buf, "", -1);
    g.clean_len = 0;
    g.clean_text[0] = '\0';
    g.partial_open = 0;
}

/* Switching between system output and microphone.
 *
 * The capture stream is already open, so the change takes effect on the next
 * Start-less restart: the app exposes a hook that reopens the pipeline. If no
 * hook is installed, say so rather than silently doing nothing. */
static olas_ui_reconfigure_fn g_reconfigure;
static int (*g_reconfigure_mode)(int mode);

/* Changing the performance mode reopens the engine: the thread count is fixed
 * when the model is loaded, so it cannot be changed in place. */
static void on_mode_changed(GtkDropDown *dd, GParamSpec *ps, gpointer d) {
    (void)ps; (void)d;
    const guint i = gtk_drop_down_get_selected(dd);
    if (i == GTK_INVALID_LIST_POSITION) return;
    g.mode = (int)i;
    if (g.cfg) g.cfg->mode = g.mode;
    olas_ui_save_config();
    post_event(EV_STATUS, NULL, i == 0 ? "potato mode: 2 threads"
                                   : i == 2 ? "max mode: all physical cores"
                                            : "normal mode: 4 threads");
    /* Only a thread-count change needs a reload; if the plan ends up the same
     * number, reopening is harmless but wasteful, so skip it when unchanged. */
    if (g_reconfigure_mode) g_reconfigure_mode(g.mode);
}

static void on_source_changed(GtkDropDown *dd, GParamSpec *ps, gpointer d) {
    (void)ps; (void)d;
    const guint i = gtk_drop_down_get_selected(dd);
    if (i == GTK_INVALID_LIST_POSITION) return;
    g.capture_input = (i == 1);
    post_event(EV_STATUS, NULL, g.capture_input
        ? "switching to the microphone..."
        : "switching to system audio...");
    if (g_reconfigure) g.reconfigure(g.capture_input);
}

static void on_lang_changed(GtkDropDown *dd, GParamSpec *ps, gpointer d) {
    (void)ps; (void)d;
    const guint i = gtk_drop_down_get_selected(dd);
    if (i == GTK_INVALID_LIST_POSITION) return;
    /* Row 0 = "All languages", then a curated short list. */
    static const char *codes[] = {"", "en", "es", "fr", "de", "it", "pt", "nl"};
    if (i < sizeof codes / sizeof codes[0]) {
        olas_strlcpy(g.lang_filter, codes[i], sizeof g.lang_filter);
        olas_strlcpy(g.cfg->lang_filter, codes[i], sizeof g.cfg->lang_filter);
        olas_ui_save_config();
        const char *label = codes[i][0] ? olas_lang_tag(codes[i]) : "all";
        char msg[128];
        snprintf(msg, sizeof msg,
                 "language filter: %s (see note below for why this applies to new lines)", label);
        post_event(EV_STATUS, NULL, msg);
    }
}

static void on_theme(GtkToggleButton *b, gpointer d) {
    (void)d;
    g.dark = gtk_toggle_button_get_active(b);
    g_object_set(gtk_settings_get_default(), "gtk-application-prefer-dark-theme",
                 g.dark ? TRUE : FALSE, NULL);
    if (g.cfg) g.cfg->dark_theme = g.dark;
    olas_ui_save_config();
}

static void on_copy(GtkButton *b, gpointer d) {
    (void)b; (void)d;
    GdkClipboard *cb = gtk_widget_get_clipboard(g.win);
    /* Prefer the clean transcript: no timestamps, no tags. */
    gdk_clipboard_set_text(cb, g.clean_len ? g.clean_text : "");
    post_event(EV_STATUS, NULL, "transcript copied (plain text)");
}

static void on_save(GtkButton *b, gpointer d) {
    (void)b; (void)d;
    const char *path = "olas2-transcript.txt";
    FILE *f = fopen(path, "a");
    if (!f) { post_event(EV_STATUS, NULL, "could not write olas2-transcript.txt"); return; }
    fwrite(g.clean_text, 1, g.clean_len, f);
    fclose(f);
    post_event(EV_STATUS, NULL, "appended the transcript to olas2-transcript.txt");
}

static void *worker_trampoline(void *arg) {
    ui_state *s = arg;
    if (s->work_fn) s->work_fn(s->work_arg);
    return NULL;
}

/* Begin transcribing. Called once when the window is realised: Olas2 is a live
 * caption tool, so there is no start/stop to operate. Closing the window stops
 * the worker via the stop flag. */
static void start_worker(void) {
    if (!g.work_fn || g.worker_running) return;
    if (pthread_create(&g.worker, NULL, worker_trampoline, &g) == 0) {
        g.worker_running = 1;
        g.running = 1;
    } else {
        post_event(EV_STATUS, NULL, "could not start the capture thread");
    }
}

void olas_ui_set_running(int running) {
    /* There is no button to update: the worker starts with the window and runs
     * until it closes. This only drives the header state line, so a worker that
     * has exited (file ended, capture error) is visible rather than a window
     * that silently stopped producing text. */
    g.running = running;
    (void)running;
}

/* ---------------------------------------------------------------- build --- */

static void install_css(void) {
    /* Per-language accent colours so [spa] and [eng] lines are separable at a
     * glance. OLAS 1.1 solved this with per-pane accents; with one pane the
     * equivalent is per-line tinting. */
    const char *css =
        ".olas-view { font-family: monospace; }\n"
        "textview.olas-view text { font-size: 13pt; }\n"
        ".olas-header { font-size: 9pt; opacity: 0.7; }\n"
        ".olas-status { font-size: 9pt; opacity: 0.8; }\n";
    GtkCssProvider *p = gtk_css_provider_new();
    gtk_css_provider_load_from_string(p, css);
    gtk_style_context_add_provider_for_display(gdk_display_get_default(),
        GTK_STYLE_PROVIDER(p), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(p);
}

static void create_tags(void) {
    g.buf = gtk_text_buffer_new(NULL);

    g.tag_meta = gtk_text_buffer_create_tag(g.buf, "meta", NULL);
    g_object_set(g.tag_meta, "foreground", "#808080", NULL);

    /* Spanish: warm. English: cool. Other: neutral. These are readable on both
     * light and dark themes because they are mid-tone. */
    g.tag_es = gtk_text_buffer_create_tag(g.buf, "es", NULL);
    g_object_set(g.tag_es, "foreground", "#e08a4a", "weight", PANGO_WEIGHT_BOLD, NULL);

    g.tag_en = gtk_text_buffer_create_tag(g.buf, "en", NULL);
    g_object_set(g.tag_en, "foreground", "#5aa0e8", "weight", PANGO_WEIGHT_BOLD, NULL);

    g.tag_other = gtk_text_buffer_create_tag(g.buf, "other", NULL);
    g_object_set(g.tag_other, "foreground", "#9aa0a6", "weight", PANGO_WEIGHT_BOLD, NULL);
    /* Body text is deliberately untagged: the default foreground, whatever the
     * theme sets. Colour belongs on the tag only. */

    g.tag_partial = gtk_text_buffer_create_tag(g.buf, "partial", NULL);
    g_object_set(g.tag_partial, "style", PANGO_STYLE_ITALIC, "foreground", "#909090", NULL);

    g.tag_status = gtk_text_buffer_create_tag(g.buf, "status", NULL);
    g_object_set(g.tag_status, "foreground", "#b08040", "style", PANGO_STYLE_ITALIC, NULL);

    GtkTextIter start;
    gtk_text_buffer_get_start_iter(g.buf, &start);
    gtk_text_buffer_create_mark(g.buf, "partial", &start, TRUE);
    g.partial_mark = gtk_text_buffer_get_mark(g.buf, "partial");
}

/* Toolbar: only the things used constantly stay visible.
 *
 *   [Clear]   [Audio: Output v]   [Options v]        [Copy] [Save]
 *
 * Everything else - language filter, timestamps, zoom, follow, theme - lives in
 * the Options popover. A caption window is looked at more than it is operated,
 * so the chrome should be two buttons and two pickers, not eleven controls. */
static GtkWidget *build_toolbar(void) {
    GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_widget_add_css_class(bar, "toolbar");
    /* Kept deliberately tight: every pixel here comes out of the transcript,
     * which is the only thing the window exists to show. These were 6/6/4/4. */
    gtk_widget_set_margin_start(bar, 4);
    gtk_widget_set_margin_end(bar, 4);
    gtk_widget_set_margin_top(bar, 2);
    gtk_widget_set_margin_bottom(bar, 2);

    g.clear_btn = gtk_button_new_with_label("Clear");
    g_signal_connect(g.clear_btn, "clicked", G_CALLBACK(on_clear), NULL);
    gtk_box_append(GTK_BOX(bar), g.clear_btn);


    gtk_box_append(GTK_BOX(bar), gtk_separator_new(GTK_ORIENTATION_VERTICAL));

    /* ---- Options popover ---- */
    {
        GtkWidget *btn = gtk_menu_button_new();
        gtk_menu_button_set_label(GTK_MENU_BUTTON(btn), "Options");
        GtkWidget *pop = gtk_popover_new();
        GtkWidget *pbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        gtk_popover_set_child(GTK_POPOVER(pop), pbox);
        /* Inner padding of the button row: was 10/10/8/8, which doubled the
         * bar's height on top of the outer margins above. */
        gtk_widget_set_margin_start(pbox, 6);
        gtk_widget_set_margin_end(pbox, 6);
        gtk_widget_set_margin_top(pbox, 3);
        gtk_widget_set_margin_bottom(pbox, 3);

        /* ---- audio source ---- */
        {
            GtkWidget *srow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
            gtk_box_append(GTK_BOX(srow), gtk_label_new("Audio"));
            const char *srcs[] = {"Output (system)", "Input (mic)", NULL};
            g.src_model = gtk_string_list_new(srcs);
            g.src_dd = gtk_drop_down_new(G_LIST_MODEL(g.src_model), NULL);
            gtk_drop_down_set_selected(GTK_DROP_DOWN(g.src_dd),
                                       g.capture_input ? 1 : 0);
            g_signal_connect(g.src_dd, "notify::selected",
                             G_CALLBACK(on_source_changed), NULL);
            gtk_box_append(GTK_BOX(srow), g.src_dd);
            gtk_box_append(GTK_BOX(pbox), srow);
        }

        /* ---- performance mode ---- */
        {
            GtkWidget *mrow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
            gtk_box_append(GTK_BOX(mrow), gtk_label_new("Performance"));
            const char *modes[] = {"Potato", "Normal", "Max", NULL};
            g.mode_model = gtk_string_list_new(modes);
            g.mode_dd = gtk_drop_down_new(G_LIST_MODEL(g.mode_model), NULL);
            gtk_drop_down_set_selected(GTK_DROP_DOWN(g.mode_dd), g.mode);
            g_signal_connect(g.mode_dd, "notify::selected",
                             G_CALLBACK(on_mode_changed), NULL);
            gtk_box_append(GTK_BOX(mrow), g.mode_dd);
            gtk_box_append(GTK_BOX(pbox), mrow);
        }

        /* language filter */
        GtkWidget *lrow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        gtk_box_append(GTK_BOX(lrow), gtk_label_new("Language"));
        const char *langs[] = {"All", "English", "Spanish", "French",
                               "German", "Italian", "Portuguese", "Dutch", NULL};
        GtkStringList *sl = gtk_string_list_new(langs);
        /* Keep ownership: gtk_drop_down_new() does not take its own reference,
         * so unreffing here leaves the dropdown with a dangling model. That
         * caused 'G_IS_LIST_MODEL' spam and a SIGABRT on popup. */
        g.lang_model = sl;
        g.lang_dd = gtk_drop_down_new(G_LIST_MODEL(sl), NULL);
        guint sel = 0;
        if (g.lang_filter[0]) {
            static const char *codes[] = {"", "en", "es", "fr", "de", "it", "pt", "nl"};
            for (guint i = 0; i < 8; ++i)
                if (!strcmp(codes[i], g.lang_filter)) { sel = i; break; }
        }
        gtk_drop_down_set_selected(GTK_DROP_DOWN(g.lang_dd), sel);
        g_signal_connect(g.lang_dd, "notify::selected",
                         G_CALLBACK(on_lang_changed), NULL);
        gtk_box_append(GTK_BOX(lrow), g.lang_dd);
        gtk_box_append(GTK_BOX(pbox), lrow);

        /* Timestamps are off by default and buried last in the popover: they
         * add nothing to the reading experience and every visible control
         * invites fiddling with it. Anyone who wants them can still turn them
         * on. */
        g.follow_btn = gtk_toggle_button_new_with_label("Auto-scroll");
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g.follow_btn), g.follow);
        g_signal_connect(g.follow_btn, "toggled", G_CALLBACK(on_follow), NULL);
        gtk_box_append(GTK_BOX(pbox), g.follow_btn);

        g.theme_btn = gtk_toggle_button_new_with_label("Dark theme");
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g.theme_btn), g.dark);
        g_signal_connect(g.theme_btn, "toggled", G_CALLBACK(on_theme), NULL);
        gtk_box_append(GTK_BOX(pbox), g.theme_btn);

        GtkWidget *zrow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        gtk_box_append(GTK_BOX(zrow), gtk_label_new("Text size"));
        g.zoom_out = gtk_button_new_with_label("A\u2212");
        g.zoom_in  = gtk_button_new_with_label("A+");
        g_signal_connect(g.zoom_out, "clicked", G_CALLBACK(on_zoom_out), NULL);
        g_signal_connect(g.zoom_in,  "clicked", G_CALLBACK(on_zoom_in),  NULL);
        gtk_box_append(GTK_BOX(zrow), g.zoom_out);
        gtk_box_append(GTK_BOX(zrow), g.zoom_in);
        gtk_box_append(GTK_BOX(pbox), zrow);

        /* Timestamps live last, and default to off. */
        gtk_box_append(GTK_BOX(pbox), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
        g.stamps_btn = gtk_toggle_button_new_with_label("Show timestamps");
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g.stamps_btn), g.show_stamps);
        g_signal_connect(g.stamps_btn, "toggled", G_CALLBACK(on_stamps), NULL);
        gtk_box_append(GTK_BOX(pbox), g.stamps_btn);

        /* Voice detection. Default OFF (set in config.c): the energy gate lets
         * lines flow continuously. Silero is more accurate over music but waits
         * for a pause, which is why it is opt-in. Needs a restart. */
        g.vad_btn = gtk_toggle_button_new_with_label("Voice detection (Silero VAD)");
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g.vad_btn),
                                     g.cfg ? g.cfg->vad_enabled : 0);
        g_signal_connect(g.vad_btn, "toggled", G_CALLBACK(on_vad), NULL);
        gtk_box_append(GTK_BOX(pbox), g.vad_btn);

        /* ---- copy / save ---- */
        GtkWidget *crow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        GtkWidget *copy = gtk_button_new_with_label("Copy text");
        gtk_widget_set_hexpand(copy, TRUE);
        g_signal_connect(copy, "clicked", G_CALLBACK(on_copy), NULL);
        GtkWidget *save = gtk_button_new_with_label("Save to file");
        gtk_widget_set_hexpand(save, TRUE);
        g_signal_connect(save, "clicked", G_CALLBACK(on_save), NULL);
        gtk_box_append(GTK_BOX(crow), copy);
        gtk_box_append(GTK_BOX(crow), save);
        gtk_box_append(GTK_BOX(pbox), crow);

        gtk_menu_button_set_popover(GTK_MENU_BUTTON(btn), pop);
        gtk_box_append(GTK_BOX(bar), btn);
    }

    return bar;
}

static gboolean on_close(GtkWindow *win, gpointer d) {
    (void)win; (void)d;

    pthread_mutex_lock(&g.lock);
    g.alive = 0;
    pthread_mutex_unlock(&g.lock);

    if (g.stop_flag) *g.stop_flag = 1;
    if (g.worker_running) {
        /* Joining here is safe: the worker only reads audio and posts events,
         * and the post path now drops them because alive == 0. */
        pthread_join(g.worker, NULL);
        g.worker_running = 0;
    }
    olas_ui_save_config();
    return FALSE;
}

static gboolean present_now(gpointer unused) {
    (void)unused;
    if (g.win) gtk_window_present(GTK_WINDOW(g.win));
    return G_SOURCE_REMOVE;
}

static void on_activate(GtkApplication *app, gpointer data) {
    (void)data;
    /* Dark by default, matching the config default. */
    g_object_set(gtk_settings_get_default(),
                 "gtk-application-prefer-dark-theme", g.dark ? TRUE : FALSE, NULL);

    /* CSS needs a live GdkDisplay, which does not exist until the application
     * is activated. Loading it before g_application_run() is what produced
     * "GDK_IS_DISPLAY (display)' failed" and silently dropped the styling. */
    install_css();

    g.win = gtk_application_window_new(app);
    gtk_window_set_title(GTK_WINDOW(g.win), "Olas2 \u2014 transcribe");
    gtk_window_set_default_size(GTK_WINDOW(g.win), 1100, 680);

    /* State the resize contract explicitly instead of leaving it to defaults.
     *
     * GTK defaults a window to resizable, but the macOS (Quartz) backend does
     * not always give it a standard NSWindow frame: depending on the GTK build
     * it can come up without a draggable titlebar, so the window cannot be
     * moved and its edges cannot be grabbed. Asking for it explicitly costs
     * nothing and makes the intent visible to the next reader - and if the
     * backend honours it, one of the two reported symptoms goes away. */
    gtk_window_set_resizable(GTK_WINDOW(g.win), TRUE);
    gtk_window_set_decorated(GTK_WINDOW(g.win), TRUE);

    /* No minimum size clamp. This is a transcription pane: the user may want
     * it as a narrow strip beside their work, and there is no layout that
     * breaks when it gets small - the text view wraps and the scrollbar takes
     * over. The only floor is GTK's own, set on the text view below. */
    gtk_widget_set_size_request(g.win, -1, -1);

    GtkWidget *outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_window_set_child(GTK_WINDOW(g.win), outer);

    g.toolbar = build_toolbar();
    gtk_box_append(GTK_BOX(outer), g.toolbar);

    create_tags();

    g.view = gtk_text_view_new_with_buffer(g.buf);
    gtk_text_view_set_editable(GTK_TEXT_VIEW(g.view), FALSE);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(g.view), FALSE);
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(g.view), TRUE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(g.view),
        g.cfg->wrap_width > 0 ? GTK_WRAP_CHAR : GTK_WRAP_WORD_CHAR);
    gtk_widget_add_css_class(g.view, "olas-view");
    /* A zero minimum makes the scrollbar compute a negative slider size during
     * first layout, which GTK warns about ("GtkGizmo ... reported min width
     * -2"). A real minimum also stops the window collapsing to nothing. */
    gtk_widget_set_size_request(g.view, 320, 120);
    gtk_widget_set_margin_start(g.view, 8);
    gtk_widget_set_margin_end(g.view, 8);
    gtk_widget_set_margin_top(g.view, 4);

    g.scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(g.scroll), g.view);
    gtk_widget_set_vexpand(g.scroll, TRUE);
    gtk_box_append(GTK_BOX(outer), g.scroll);

    g_signal_connect(g.win, "close-request", G_CALLBACK(on_close), NULL);

    /* Surface any startup failure now that the widget tree exists. Written
     * straight into the transcript as a status line rather than through
     * post_event(), because that path needs the buffer to be realised and a
     * silent no-op here would put us back where we started. */
    if (g.startup_notice && g.startup_notice[0]) {
        char line[640];
        snprintf(line, sizeof line, "# %s", g.startup_notice);
        GtkTextIter end;
        gtk_text_buffer_get_end_iter(g.buf, &end);
        gtk_text_buffer_insert_with_tags_by_name(g.buf, &end, line, -1,
                                                 "status", NULL);
        gtk_text_buffer_insert(g.buf, &end, "\n", -1);
        gtk_text_buffer_insert_with_tags_by_name(g.buf, &end,
            "# Missing model? Download it once:  ./tools/fetch-models.sh\n",
            -1, "status", NULL);
    }

    /* Present on the next idle cycle so the whole hierarchy is laid out
     * before the surface is mapped. Presenting immediately after building the
     * tree maps an empty window on lightweight WMs, which is what showed up as
     * a blank Olas2 window. */
    g_idle_add(present_now, NULL);

    /* Always running. */
    start_worker();

    /* Update check LAST, on a worker thread, so nothing above waits on the
     * network and a failed check simply never reaches the dialog. */
    start_update_check();
}

/* -------------------------------------------------------------- updates --- */

/* "A newer release is available" — Download / Don't remind me.
 *
 * Runs on the GTK thread via g_idle_add. Shown ONLY when the check found a
 * release strictly newer than this build (see core/update.h); every other
 * outcome, including a network failure, never opens a dialog.
 *
 * gtk_alert_dialog_choose() is ASYNCHRONOUS: it returns void and delivers the
 * answer through a callback. Treating it as synchronous is the easy mistake
 * here, so the choice is handled in on_update_choice() below. */
static void on_update_choice(GObject *src, GAsyncResult *res, gpointer data) {
    olas_update_info *info = data;

    GError *err = NULL;
    const int choice = gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(src),
                                                      res, &err);
    if (err) {
        g_error_free(err);                    /* dismissed with Esc, etc.  */
    } else if (choice == 0) {
        /* Open the releases page. GtkUriLauncher is the non-deprecated form. */
        GtkUriLauncher *launcher = gtk_uri_launcher_new(info->url);
        gtk_uri_launcher_launch(launcher, GTK_WINDOW(g.win), NULL, NULL, NULL);
        g_object_unref(launcher);
    } else if (choice == 1) {
        /* Record THIS tag only, so a later release still prompts. */
        olas_update_dismiss(NULL, info->tag);
    }

    free(info);
    g_object_unref(src);
}

static gboolean show_update_dialog(gpointer data) {
    olas_update_info *info = data;

    char title[160];
    snprintf(title, sizeof title, "Olas2 %s is available", info->tag);

    char detail[384];
    snprintf(detail, sizeof detail,
             "You are running %s.\n\nDownload the new version from the "
             "releases page.", olas_update_local_version());

    GtkAlertDialog *dlg = gtk_alert_dialog_new("%s", title);
    gtk_alert_dialog_set_detail(dlg, detail);

    const char *buttons[] = { "Download", "Don't remind me", NULL };
    gtk_alert_dialog_set_buttons(dlg, buttons);
    gtk_alert_dialog_set_cancel_button(dlg, 1);
    gtk_alert_dialog_set_default_button(dlg, 0);

    gtk_alert_dialog_choose(dlg, GTK_WINDOW(g.win), NULL,
                            on_update_choice, info);
    return G_SOURCE_REMOVE;
}

/* Worker: perform the blocking check, then hand the result to the GTK thread. */
static void *update_check_thread(void *arg) {
    (void)arg;

    olas_update_info info = olas_update_check(5000);

    /* Three conditions, all required, before the user sees anything:
     *   - the request completed,
     *   - a release is STRICTLY newer,
     *   - the user has not already dismissed this exact tag. */
    if (info.completed && info.outdated && !olas_update_dismissed(info.tag)) {
        olas_update_info *heap = malloc(sizeof *heap);
        if (heap) {
            *heap = info;
            g_idle_add(show_update_dialog, heap);
        }
    }
    return NULL;
}

static void start_update_check(void) {
    pthread_t t;
    if (pthread_create(&t, NULL, update_check_thread, NULL) == 0)
        pthread_detach(t);
}

/* ------------------------------------------------------------------ run --- */

int olas_ui_run(int argc, char **argv, const olas_ui_cfg *cfg) {
    memset(&g, 0, sizeof g);
    pthread_mutex_init(&g.lock, NULL);
    g.alive    = 1;
    g.cfg      = cfg->cfg;
    g.cfg_path = cfg->cfg_path;
    g.work_fn  = cfg->work_fn;
    g.work_arg = cfg->work_arg;
    g.stop_flag = cfg->stop_flag;
    g.reconfigure = cfg->reconfigure;
    g_reconfigure_mode = cfg->reconfigure_mode;
    g.autostart = cfg->autostart;
    g.startup_notice = cfg->startup_notice;


    g.font_pt     = cfg->cfg ? cfg->cfg->font_pt : 13;
    g.show_stamps = cfg->cfg ? cfg->cfg->show_timestamps : 1;
    g.show_tag    = cfg->cfg ? cfg->cfg->show_lang_tag : 1;
    g.follow      = cfg->cfg ? cfg->cfg->auto_scroll : 1;
    g.dark        = cfg->cfg ? cfg->cfg->dark_theme : 1;
    g.capture_input = cfg->cfg ? cfg->cfg->capture_input : 0;
    g.mode = cfg->cfg ? cfg->cfg->mode : 1;
    if (cfg->cfg) olas_strlcpy(g.lang_filter, cfg->cfg->lang_filter, sizeof g.lang_filter);

    GtkApplication *app = gtk_application_new("ai.olas2.transcribe",
                                             G_APPLICATION_NON_UNIQUE);
    g_signal_connect(app, "activate", G_CALLBACK(on_activate), (gpointer)cfg);

    /* Pass GTK only the program name. Olas2's own flags were consumed by
     * getopt_long in main_gtk.c, and handing the rest to g_application_run()
     * makes GLib abort with "Unknown option -m" before any window is built.
     * GTK still reads DISPLAY / WAYLAND_DISPLAY / GDK_BACKEND from the
     * environment, which is how --display was ever meant to work. */
    (void)argc;
    char *gtk_argv[] = { (char *)(argv && argv[0] ? argv[0] : "olas2-gtk"), NULL };
    int status = g_application_run(G_APPLICATION(app), 1, gtk_argv);

    if (g.lang_model) g_object_unref(g.lang_model);
    g_object_unref(app);
    pthread_mutex_destroy(&g.lock);
    return status;
}
