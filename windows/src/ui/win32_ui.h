/* win32_ui.h — the Olas2 window.
 *
 * ONE pane, because Parakeet detects the language itself: a second pane would
 * show the same text. That is the whole difference from Olas-Win 1.6's UI,
 * which had to run two monolingual models side by side to show English and
 * Spanish at once. Everything else here — the dark theme, the RichEdit
 * transcript, the Options menu, resize handling, the update prompt — is carried
 * over from that window, because it works and there is no reason to rewrite it.
 *
 * THREADING — the rule that matters in this interface
 * ---------------------------------------------------
 * Win32 is single-threaded. The pipeline calls the sink callbacks from its
 * decoder thread. Nothing in ui/win32_ui.cpp may touch a window from that
 * thread, so every callback marshals: the text is copied, PostMessage'd to the
 * UI thread, and the heap copy is freed there. Getting this wrong produces
 * crashes that look random and are not.
 *
 * The same applies in reverse: the UI never calls into the pipeline. When the
 * user changes the audio source or the performance mode, it sets a request flag
 * and tells the owner, which wakes the worker; the worker is the only thread
 * allowed to tear down and rebuild a pipeline.
 */
#ifndef OLAS2_WIN32_UI_H
#define OLAS2_WIN32_UI_H

#include <stdint.h>

#include "config.h"
#include "plan.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- callbacks the UI invokes. All on the UI thread. ---- */

/* The user picked a different audio source. `is_mic` is 1 for the microphone,
 * 0 for system output. The owner records the request and wakes the worker. */
typedef void (*olas_ui_source_fn)(int is_mic);

/* The user picked a different performance mode. The owner records the request
 * and wakes the worker, which rebuilds the engine with the new thread count. */
typedef void (*olas_ui_mode_fn)(int mode);

/* The user asked for a transcript file. `text` is the plain transcript: no
 * timestamps, no language tags. */
typedef void (*olas_ui_save_fn)(const char *text);

typedef struct {
    /* Live config, owned by the caller and edited in place by the UI, so that
     * a later olas_config_save() writes what the user actually chose. */
    olas_config       *cfg;
    const char        *cfg_path;

    olas_ui_source_fn  on_source;
    olas_ui_mode_fn    on_mode;
    olas_ui_save_fn    on_save;

    /* "Olas2 2.0.0 — parakeet", shown in the title bar. */
    const char        *title;
    /* One line for the status strip: the source being recorded. */
    const char        *source_name;

    /* Written into the pane as the first status line, once the window exists.
     *
     * Needed because olas_ui_post_status() posts a window message, and a
     * message posted before the window is created is lost. A missing speech
     * model used to abort before the window existed at all, so the only thing
     * the user ever saw was a dialog and an exit. NULL or "" = nothing to say. */
    const char        *startup_notice;
} olas_ui_cfg;

/* Build the window. Returns 1 on success. Call once, before olas_ui_run(). */
int  olas_ui_init(const olas_ui_cfg *cfg);

/* Run the message loop. Blocks until the window closes. */
void olas_ui_run(void);

/* Thread-safe. Post a finished line. `lang` is a canonical code ("es"), or "". */
void olas_ui_post_line(const char *lang, const char *text);

/* Thread-safe. Post in-progress text for the line being decoded. */
void olas_ui_post_partial(const char *lang, const char *text);

/* Thread-safe. Post a status/problem line, shown with a "# " prefix. */
void olas_ui_post_status(const char *text);

/* Thread-safe. "A new version is available" prompt. No-op if the window is not
 * up yet or `url` is empty. All strings are UTF-8. */
void olas_ui_show_update_prompt(const char *tag, const char *name,
                                const char *local, const char *url);

/* UI thread. Destroy the window and free everything. */
void olas_ui_shutdown(void);

#ifdef __cplusplus
}
#endif

#endif /* OLAS2_WIN32_UI_H */
