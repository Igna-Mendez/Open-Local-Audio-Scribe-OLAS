/* ui_gtk.h — the GTK4 interface.
 *
 * Threading contract, and it is the whole reason this is a separate module:
 * olas_ui_* may be called from any thread, but GTK itself is single-threaded.
 * Every update function here marshals onto the GTK main loop via g_idle_add and
 * copies any string it was handed, because the engine's buffers are only valid
 * for the duration of the call.
 *
 * The UI owns no audio and no model. It displays text and emits commands
 * (start/stop, clear, options) which main_gtk.c acts on.
 */
#ifndef OLAS2_UI_GTK_H
#define OLAS2_UI_GTK_H

#include "config.h"
#include "sink.h"

/* Work function run on a worker thread when the user presses Start.
 * It must return when *stop becomes non-zero. */
typedef void (*olas_ui_thread_fn)(void *arg);

/* Called when the user switches between system output and microphone.
 * `use_input` is 1 for the microphone, 0 for system audio. The application
 * reopens the capture stream and resumes. */
typedef void (*olas_ui_reconfigure_fn)(int use_input);

/* Called when the performance mode changes. `mode` is an olas_mode value. */
typedef int (*olas_ui_mode_fn)(int mode);

typedef struct {
    olas_config *cfg;            /* mutated in place by the options bar */
    const char *cfg_path;        /* where to persist option changes, or NULL */

    /* Fills `out` with "label;source-name" lines for the device picker and
     * returns how many. Called once, before the window is built. NULL = no
     * picker entries beyond "auto". */
    int (*list_devices)(char *out, size_t out_sz);

    /* Receives the chosen source name ("auto" for the default). The UI calls
     * this when the picker changes, so main_gtk can stash it for the next
     * capture open. */
    void (*on_device_chosen)(const char *source_name);
    olas_ui_thread_fn work_fn;
    void   *work_arg;
    volatile int *stop_flag;     /* set to 1 to ask the worker to finish */
    olas_ui_reconfigure_fn reconfigure;
    olas_ui_mode_fn        reconfigure_mode;
    int     autostart;           /* begin transcribing on launch */

    /* Shown in the header as soon as the window exists.
     *
     * Needed because olas_ui_set_status() posts an event, and an event posted
     * before the window is built is simply lost. When startup fails (missing
     * model, no loopback device) this is the only way the user ever learns
     * why, especially if they launched from Finder instead of a terminal. */
    const char *startup_notice;

    /* "A newer release is available" prompt.
     *
     * Set from a WORKER thread once the check completes, so the window is
     * never blocked on the network. NULL means nothing to say, which is the
     * case whenever the check failed or the build is current — see
     * core/update.h. The two callbacks are NULL-safe. */
    void (*on_update_dismiss)(const char *tag);
} olas_ui_cfg;

/* Create the window and run the GTK main loop. Returns the process exit
 * status. Blocks until the window is closed. */
int olas_ui_run(int argc, char **argv, const olas_ui_cfg *cfg);

/* Sink that forwards transcript events into the window. Valid for the lifetime
 * of the UI; safe to call from the engine thread. Returns 0 on success. */
int olas_ui_sink(olas_sink *out);

/* Reflect engine state in the header without going through a full line. */
void olas_ui_set_status(const char *msg);
void olas_ui_set_running(int running);

/* Persist the current display options to cfg_path, if one was given. */
void olas_ui_save_config(void);

#endif /* OLAS2_UI_GTK_H */
