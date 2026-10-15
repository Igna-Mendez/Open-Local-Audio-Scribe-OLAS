#pragma once
#include <string>
#include <vector>

// Win32 UI for OLAS.  Owns one "pane" per language, each pane containing a
// header (language label, Start/Stop, Detach) and a read-only RichEdit
// transcript.  Panes can be detached into standalone top-level windows.

typedef void (*olas_toggle_fn)(int slot);
typedef void (*olas_device_fn)(int device_index);

// Build the main window with one pane per language (max 2). Returns 1 on
// success, 0 on failure. Call before win32_ui_run.
// `languages` are the codes ("en", "es"); `tags` are the language plus model
// size ("en-med") and are what the pane headers show. `tags` may be empty or
// shorter than `languages`, in which case the code is used.
int  win32_ui_init(const std::vector<std::string> &languages,
                   const std::vector<std::string> &tags);

// Tells the UI which model folder each pane is currently running, so the
// Options > Pane N model menus show the right ticks. One entry per running
// pane, in pane order; the folder names come from the catalog. Called once,
// after win32_ui_init and before win32_ui_run.
void win32_ui_set_current_models(const std::vector<std::string> &folders);

// True if the user changed a pane's model since start-up, i.e. the setting is
// saved but not in effect until the next launch.
int  win32_ui_model_choice_changed(void);

// Populate the device combo using capture_device_count()/capture_device_name()
// from capture.h. Call after win32_ui_init.
void win32_ui_populate_devices(int default_index);

// Run the message loop (blocks until the main window closes). Registers the
// toggle/device callbacks. The UI will invoke them on the UI thread.
void win32_ui_run(olas_toggle_fn on_toggle, olas_device_fn on_device);

// Thread-safe: post a transcript update for pane `slot`.
void win32_ui_post_update(int slot, const char *prefix, const char *body,
                          int is_final, int is_error);

// Thread-safe: post a status-bar message.
void win32_ui_post_status(const char *text);

// UI-thread: update the Start/Stop button label of a pane.
void win32_ui_set_pane_enabled(int slot, int enabled);

// UI-thread: destroy the window and free resources.
void win32_ui_shutdown();

// Thread-safe: post a "new version available" prompt to the UI thread.
// Does nothing if the main window isn't up yet or `url` is empty.
// `tag` is the release version, `name` its title (may be empty), `local`
// this build's label. All three are UTF-8; the UI converts them.
void win32_ui_show_update_prompt(const char* tag, const char* name,
                                 const char* local, const char* url);
