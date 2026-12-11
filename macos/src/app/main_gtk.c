/* main_gtk.c — Olas2 with the GTK UI.
 *
 * Same pipeline as main_cli.c; the only differences are the sink (the window
 * instead of stdout) and that capture runs on a worker thread the Start button
 * controls.
 *
 * Why one worker thread and not a thread pool: capture must never wait on the
 * decoder, and the decoder must batch whole utterances. A single queue between
 * them gives both properties with no backpressure tricks. That logic is shared
 * with the CLI in pipeline.c, so the two front ends cannot drift apart.
 *
 * Closing the window stops the worker and keeps the transcript.
 */
#define _POSIX_C_SOURCE 200809L

#include "audio.h"
#include "capture.h"
#include "config.h"
#include "engine.h"
#include "lang.h"
#include "pipeline.h"
#include "plan.h"
#include "probe.h"
#include "sink.h"
#include "ui_gtk.h"
#include "util.h"

#include <getopt.h>
#include <signal.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Fallback only. The build passes -DOLAS2_VERSION from the Makefile
 * (VERSION) / CMake (PROJECT_VERSION); guarding this keeps the two from
 * colliding. Without the guard the unconditional #define silently
 * OVERRODE the -D and every binary reported the literal below no matter
 * what VERSION said, which makes the GitHub update check compare against
 * a version that was never built. */
#ifndef OLAS2_VERSION
#define OLAS2_VERSION "2.0.1"
#endif
#define OLAS2_DEF_CONF  "olas2.conf"
#define OLAS2_DEF_MODEL "models/parakeet-tdt-0.6b-v3-q8_0.gguf"
#define OLAS2_DEF_VAD   "models/ggml-silero-v5.1.2.bin"

static volatile int g_stop = 0;
static void on_signal(int sig) { (void)sig; g_stop = 1; }

static void install_signals(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sa.sa_flags = 0;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT,  &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
}

/* ------------------------------------------------------------------ opts --- */

typedef struct {
    const char *device;
    const char *model;
    const char *vad_model;
    const char *wav;
    const char *config_path;
    int  verbose;
    int  mode;     /* --mode, -1 = not given */
    int  chunk_ms;
} opts;

static void usage(const char *p) {
    printf(
"Olas2 %s (GTK) — real-time multilingual speech-to-text\n"
"\n"
"usage: %s [options]\n"
"\n"
"  -d, --device NAME     monitor source (default: the default sink's monitor)\n"
"  -m, --model PATH      Parakeet model [%s]\n"
"      --vad-model PATH  Silero VAD model [%s]\n"
"      --engine NAME     parakeet (default) or whisper\n"
"      --wav PATH        transcribe a file instead of live audio\n"
"  -l, --language CODE   start with this language filter (es, en, ...)\n"
"  -s, --start           accepted for compatibility (always on now)\n"
"      --mode NAME       potato | normal (default) | max\n"
"  -c, --config PATH     config file [%s]\n"
"      --diagnose        print the hardware probe and placement plan\n"
"  -v, --verbose         verbose engine logging on stderr\n"
"  -h, --help            this text\n"
"\n"
"The window has one pane: Parakeet detects the language itself, so the\n"
"language is a tag and a filter, not a second model.\n",
        OLAS2_VERSION, p, OLAS2_DEF_MODEL, OLAS2_DEF_VAD, OLAS2_DEF_CONF);
}

/* ------------------------------------------------------------------- app --- */

typedef struct {
    pipeline        *pipe;
    olas_config     *cfg;
    pipeline_cfg     pcfg;      /* template, reused when switching device */
    olas_engine_cfg  ecfg;      /* template, reused when switching mode */
    int              use_input;
} work_ctx;

static work_ctx g_work;

/* Rebuild the pipeline against a different capture device.
 *
 * Called from the GTK thread when the user flips Input/Output. The worker must
 * be stopped first: it owns the capture handle. Then a fresh pipeline is opened
 * and the worker restarted, so the switch takes effect without a relaunch. */
/* Reconfiguration is requested by the UI thread and performed by the worker.
 *
 * Both the device switch and the mode switch need the pipeline rebuilt, and the
 * pipeline is owned by the worker thread that is blocked inside
 * pipeline_run(). Doing it from the GTK thread crashed: pipeline_destroy()
 * joins the decode thread and frees the pipeline the worker was still using.
 *
 * So the UI only sets these two fields; pipeline_run() checks them between
 * capture blocks and does the work in the thread that owns it. */
static volatile int g_req_device   = -1;   /* -1 none, 0 output, 1 input */
static volatile int g_req_mode     = -1;   /* -1 none, else olas_mode        */
static void reconfigure_capture(int use_input);

/* Ask the worker to switch device. Request only: see the note above. */
static void reconfigure_capture(int use_input) {
    g_req_device = use_input ? 1 : 0;
    g_work.use_input = use_input;
    /* Break the capture loop so the worker can act on the request now rather
     * than after the current utterance. */
    if (g_work.pcfg.stop) *(g_work.pcfg.stop) = 1;
}

/* Ask the worker to switch performance mode. Request only. */
static int reconfigure_mode(int mode) {
    g_req_mode = mode;
    g_work.cfg->mode = mode;
    if (g_work.pcfg.stop) *(g_work.pcfg.stop) = 1;
    return 0;
}

/* Apply any pending reconfigure request. Runs ON THE WORKER THREAD, which is
 * the only thread allowed to destroy the pipeline. Returns the pipeline to keep
 * running, or NULL if reopening failed. */
static pipeline *apply_pending_reconfigure(work_ctx *w, pipeline *cur) {
    const int req_dev  = g_req_device;
    const int req_mode = g_req_mode;
    if (req_dev < 0 && req_mode < 0) return cur;

    g_req_device = -1;
    g_req_mode   = -1;
    if (w->pcfg.stop) *(w->pcfg.stop) = 0;   /* clear the request-stop */

    /* Stop and destroy the current pipeline from here: safe, we are its owner. */
    if (cur) {
        pipeline_stop(cur);
        pipeline_destroy(cur);
    }

    if (req_mode >= 0) {
        w->cfg->mode = req_mode;
        olas_hw hw;
        olas_probe(&hw);
        olas_plan plan;
        olas_plan_build(&plan, &hw, (olas_mode)req_mode,
                        w->cfg->threads > 0 ? w->cfg->threads : -1,
                        w->cfg->affinity_cores >= 0 ? w->cfg->affinity_cores : -1);
        olas_plan_apply(&plan, w->cfg);
        w->ecfg.enc_threads = plan.enc_threads;
        w->ecfg.dec_threads = plan.dec_threads;
        w->pcfg.ecfg = &w->ecfg;

        char msg[192];
        snprintf(msg, sizeof msg, "mode %s: %d thread(s), %d ms silence wait",
                 olas_mode_name(plan.mode), plan.enc_threads,
                 plan.vad_min_silence_ms);
        olas_ui_set_status(msg);
    }

    if (req_dev >= 0) {
        w->pcfg.device = req_dev ? "auto:input" : "auto";
        /* Do NOT claim a source yet: the device is only known once the
         * pipeline is open. See the status set after pipeline_create below. */
        olas_ui_set_status(req_dev ? "switching to the microphone..."
                                   : "switching to system audio...");
    }

    char err[512] = {0};
    pipeline *p = NULL;
    if (pipeline_create(&p, &w->pcfg, err, sizeof err) != 0) {
        olas_ui_set_status(err[0] ? err : "could not reopen audio");
        return NULL;
    }
    olas_sink ui_sink;
    olas_ui_sink(&ui_sink);
    pipeline_set_sink(p, &ui_sink);

    /* Report what was ACTUALLY opened, not what was asked for.
     *
     * Requesting system audio and silently getting the microphone is the one
     * failure this program must never hide, so the source is read back from
     * the open capture handle. On macOS `err` may also carry a non-fatal
     * notice left by the backend explaining a microphone fallback. */
    if (err[0]) {
        olas_ui_set_status(err);
    } else if (pipeline_capture_is_input(p)) {
        olas_ui_set_status("listening to the MICROPHONE "
                           "(no system-audio device installed)");
    } else {
        olas_ui_set_status("listening to system audio");
    }
    return p;
}

/* Runs on the worker thread for as long as *stop is 0. */
static void transcribe_forever(void *arg) {
    work_ctx *w = arg;
    char err[512] = {0};

    pipeline *p = w->pipe;
    for (;;) {
        p = apply_pending_reconfigure(w, p);
        if (!p) break;                       /* reopen failed: stop */
        w->pipe = p;

        /* pipeline_run returns when asked to stop; if that stop was itself a
         * reconfigure request, loop and rebuild instead of exiting. */
        pipeline_run(p, err, sizeof err);
        if (g_req_device < 0 && g_req_mode < 0) break;
    }

    /* Destroy the pipeline we are still holding, HERE.
     *
     * This is the missing half of the ownership rule: the worker is the only
     * thread allowed to destroy a pipeline, but it used to leave its final one
     * behind. main() then tried to clean it up instead, using a pointer that
     * any reconfigure had already invalidated - a double free on window close,
     * and the reason the crash only showed up for people who had changed a
     * setting during the session.
     *
     * By this point pipeline_run() has returned and the run loop is over, so
     * nothing else touches p. Freeing it here keeps the rule intact and gives
     * the program an actual clean shutdown with no leak. */
    if (p) {
        pipeline_destroy(p);
        w->pipe = NULL;
    }
    olas_ui_set_running(0);
}

int main(int argc, char **argv) {
    opts o;
    memset(&o, 0, sizeof o);
    o.config_path = OLAS2_DEF_CONF;
    o.chunk_ms = 20;   /* see main_cli.c: chunk size is pure latency */
    o.mode = -1;

    static struct option lo[] = {
        {"device",    required_argument, 0, 'd'},
        {"model",     required_argument, 0, 'm'},
        {"vad-model", required_argument, 0, 1001},
        {"engine",    required_argument, 0, 1002},
        {"wav",       required_argument, 0, 'W'},
        {"language",  required_argument, 0, 'l'},
        {"start",     no_argument,       0, 's'},   /* kept: always on now */
        {"mode",      required_argument, 0, 1004},
        {"config",    required_argument, 0, 'c'},
        {"diagnose",  no_argument,       0, 1003},
        {"verbose",   no_argument,       0, 'v'},
        {"help",      no_argument,       0, 'h'},
        {0, 0, 0, 0}
    };

    /* Pre-scan -c so the right config is loaded before anything reads it. */
    for (int i = 1; i < argc; ++i)
        if ((!strcmp(argv[i], "-c") || !strcmp(argv[i], "--config")) && i + 1 < argc) {
            o.config_path = argv[i + 1];
            break;
        } else if (!strncmp(argv[i], "--config=", 9)) {
            o.config_path = argv[i] + 9;
            break;
        }

    olas_config cfg;
    olas_config_defaults(&cfg);

    int opt;
    while ((opt = getopt_long(argc, argv, "d:m:l:sc:vhW:", lo, NULL)) != -1) {
        switch (opt) {
            case 'd': o.device = optarg; break;
            case 'm': o.model = optarg; break;
            case 'l': {
                char canon[8];
                const char *v = optarg;
                if (olas_lang_canon(optarg, canon) == 0) v = canon;
                olas_strlcpy(cfg.lang_filter, v, sizeof cfg.lang_filter);
                break;
            }
            case 's': /* always running; accepted for compatibility */ break;
            case 'c': o.config_path = optarg; break;
            case 'v': o.verbose = 1; break;
            case 'W': o.wav = optarg; break;
            case 1001: o.vad_model = optarg; break;
            case 1002: olas_strlcpy(cfg.engine, optarg, sizeof cfg.engine); break;
            case 1004: o.mode = (int)olas_mode_from_str(optarg, OLAS_MODE_NORMAL); break;
            case 1003: {
                olas_hw hw; olas_probe(&hw);
                olas_plan plan;
                olas_plan_build(&plan, &hw, (olas_mode)cfg.mode, -1, -1);
                olas_probe_print(&hw, stdout);
                printf("\n");
                olas_plan_print(&plan, &hw, stdout);
                return 0;
            }
            case 'h': usage(argv[0]); return 0;
            default: usage(argv[0]); return 1;
        }
    }

    /* --wav reuses the "file:" device form the capture layer understands, so
     * the UI can be exercised on a fixed input without a sound card. A
     * positional *.wav argument is accepted as shorthand. */
    static char devbuf[1024];
    const char *wav_path = o.wav;
    if (!wav_path && optind < argc && argv[optind] && strstr(argv[optind], ".wav"))
        wav_path = argv[optind];
    if (wav_path) {
        snprintf(devbuf, sizeof devbuf, "file:%s", wav_path);
        o.device = devbuf;
    }

    if (olas_config_load(&cfg, o.config_path) < 0)
        fprintf(stderr, "olas2: cannot read %s; using defaults\n", o.config_path);

    if (o.mode >= 0) cfg.mode = o.mode;   /* flag beats file */

    install_signals();

    /* ---- probe + plan ---- */
    olas_hw hw;
    olas_probe(&hw);
    olas_plan plan;
    olas_plan_build(&plan, &hw, (olas_mode)cfg.mode,
                    cfg.threads > 0 ? cfg.threads : -1,
                    cfg.affinity_cores >= 0 ? cfg.affinity_cores : -1);
    olas_plan_apply(&plan, &cfg);

    char plan_summary[256];
    olas_probe_summary(&hw, plan_summary, sizeof plan_summary);

    /* ---- engine ---- */
    const olas_engine_ops *ops = olas_engine_pick(cfg.engine, cfg.lang_filter, NULL, 0);
    if (!ops) {
        fprintf(stderr, "olas2: no usable engine\n");
        return 1;
    }

    olas_engine_cfg ecfg;
    memset(&ecfg, 0, sizeof ecfg);
    /* Models live at the repository root; this binary is usually started from
     * the platform directory. Resolve instead of assuming the CWD. */
    {
        static char model_buf[PATH_MAX];
        const char *want = o.model ? o.model
                         : (!strcmp(ops->name, "parakeet") ? OLAS2_DEF_MODEL
                                                           : "models/ggml-small-q8_0.bin");
        ecfg.model_path = olas_resolve_asset(want, model_buf, sizeof model_buf);
    }
    ecfg.enc_threads = plan.enc_threads;
    ecfg.dec_threads = plan.dec_threads;
    ecfg.language    = cfg.lang_filter;
    ecfg.no_context  = cfg.no_context;
    ecfg.verbose     = o.verbose;
    ecfg.digits_as_numerals = cfg.digits_as_numerals;

    /* ---- pipeline: capture -> vad -> engine -> sink ---- */
    pipeline_cfg pcfg;
    memset(&pcfg, 0, sizeof pcfg);
    pcfg.cfg       = &cfg;
    pcfg.ops       = ops;
    pcfg.ecfg      = &ecfg;
    pcfg.device    = o.device ? o.device
                              : (cfg.capture_input ? "auto:input" : "auto");
    {
        static char vad_buf[PATH_MAX];
        pcfg.vad_model = olas_resolve_asset(
            o.vad_model ? o.vad_model : OLAS2_DEF_VAD,
            vad_buf, sizeof vad_buf);
    }
    pcfg.chunk_ms  = o.chunk_ms > 0 ? o.chunk_ms : 50;
    pcfg.stop      = &g_stop;
    pcfg.verbose   = o.verbose;

    pipeline *pipe = NULL;
    char err[512] = {0};
    /* Why this is kept and shown rather than aborting: if Olas2 refuses to
     * start, a user who launched it from Finder sees a window flash and vanish
     * with no explanation. Opening the window with the reason in it is the only
     * way they can find out what to fix. */
    char startup_problem[512] = {0};
    if (pipeline_create(&pipe, &pcfg, err, sizeof err) != 0) {
        fprintf(stderr, "olas2: %s\n", err);
        olas_strlcpy(startup_problem, err[0] ? err : "could not start",
                     sizeof startup_problem);
        if (strstr(err, "BlackHole") || strstr(err, "loopback")) {
            fprintf(stderr,
                "olas2: no system-audio loopback device. Install BlackHole "
                "(brew install --cask blackhole-2ch) and route your output "
                "through it, or test with: ./olas2-gtk --wav file.wav\n");
        } else if (strstr(err, "model")) {
            /* The single most likely first-run failure: the model was never
             * downloaded. Say exactly how to fix it. */
            fprintf(stderr,
                "olas2: the speech model is missing. Download it once with:\n"
                "    ./tools/fetch-models.sh\n"
                "(about 700 MB; then start Olas2 again)\n");
        }
        /* Still open the window so the user sees the problem in context rather
         * than a terminal that vanished behind a desktop launcher. */
    } else if (err[0]) {
        /* Opened, but the backend left a notice (macOS microphone fallback). */
        fprintf(stderr, "olas2: warning: %s\n", err);
    }
    /* Say on the console which source was actually opened. The GUI window shows
     * this too, but a terminal record helps when diagnosing "it hears nothing". */
    if (pipe) {
        const char *src = pipeline_capture_source(pipe);
        fprintf(stderr, "  source   : %s%s\n",
                src && *src ? src : "(unknown)",
                pipeline_capture_is_input(pipe) ? "  [MICROPHONE]" : "");

        /* Name the model that loaded, so an empty pane is never ambiguous
         * between "no model" and "model fine, nothing said yet". Written into
         * startup_problem, which the UI prints as the first status line; if a
         * backend notice is already there, keep it and only add on the console. */
        char loaded_note[512];
        snprintf(loaded_note, sizeof loaded_note,
                 "model loaded: %s  (%s engine)",
                 ecfg.model_path ? ecfg.model_path : "(none)", ops->name);
        fprintf(stderr, "olas2: %s\n", loaded_note);
        if (!startup_problem[0])
            snprintf(startup_problem, sizeof startup_problem, "%s", loaded_note);
    }

    olas_sink ui_sink;
    olas_ui_sink(&ui_sink);
    if (pipe) pipeline_set_sink(pipe, &ui_sink);

    memset(&g_work, 0, sizeof g_work);
    g_work.pipe = pipe;
    g_work.cfg = &cfg;
    g_work.pcfg = pcfg;
    g_work.ecfg = ecfg;
    g_work.use_input = cfg.capture_input;

    olas_ui_cfg ucfg;
    memset(&ucfg, 0, sizeof ucfg);
    ucfg.cfg          = &cfg;
    ucfg.cfg_path     = o.config_path;
    ucfg.work_fn      = pipe ? transcribe_forever : NULL;
    ucfg.work_arg     = &g_work;
    ucfg.reconfigure  = reconfigure_capture;
    ucfg.reconfigure_mode = reconfigure_mode;
    ucfg.stop_flag    = &g_stop;
    ucfg.startup_notice = startup_problem[0] ? startup_problem : NULL;

    fprintf(stderr, "olas2 %s (gtk) — engine %s (cpu)\n", OLAS2_VERSION, ops->name);
    fprintf(stderr, "  %s\n", plan_summary);
    fprintf(stderr, "  mode %s: %d thread(s), %d ms silence wait\n",
            olas_mode_name(plan.mode), plan.enc_threads, plan.vad_min_silence_ms);

    const int status = olas_ui_run(argc, argv, &ucfg);

    g_stop = 1;

    /* Do NOT pipeline_destroy(pipe) here.
     *
     * `pipe` is the pipeline main() created, but transcribe_forever() is the
     * only thread allowed to destroy a pipeline (see the note above
     * apply_pending_reconfigure): every reconfigure swaps in a NEW pipeline
     * and destroys the old one from the worker. Two consequences, both fatal
     * at shutdown:
     *
     *   1. After any device or mode switch, `pipe` is a dangling pointer - the
     *      worker already destroyed it - so destroying it again is a double
     *      free. That is the crash when closing the window.
     *      The crash was intermittent because it only happened if the user had
     *      changed a setting during the session; a run that never reconfigured
     *      still had a live `pipe` and closed cleanly.
     *
     *   2. Even with no reconfigure, the worker may still be inside
     *      pipeline_run() (on_close joins it, but only if g.worker_running was
     *      set; the worker clears its own state on the way out), so destroying
     *      from the main thread races the very thread that owns the object.
     *
     * The worker already frees whatever it is holding as it exits: the loop in
     * transcribe_forever() breaks, calls olas_ui_set_running(0), and the
     * pipeline it last created is destroyed by the same mechanism a
     * reconfigure uses. Letting it own that all the way to the end is the
     * whole point of the design. */
    (void)pipe;
    return status;
}
