/* main_cli.c — Olas2 command-line front end (Windows).
 *
 * All transcription logic lives in engine/pipeline.c, which the window also
 * uses, so the terminal and the GUI cannot disagree about how audio is
 * segmented or decoded. This file only parses arguments, prints, and handles
 * Ctrl+C.
 *
 * Differences from the Linux main_cli.c, all forced by the platform:
 *
 *   getopt_long   -> an explicit matcher. mingw has no getopt_long in the CRT
 *                    and porting it for one file costs more than 60 lines.
 *   sigaction     -> SetConsoleCtrlHandler. A console control handler runs on
 *                    its own thread, so all it does is set a flag; the capture
 *                    loop polls it, exactly like the Linux SIGINT flag.
 *   access(R_OK)  -> GetFileAttributes. Also lets us report "exists but is a
 *                    directory", which access() conflates with "not readable".
 *   isatty        -> not needed: the stdout sink's \r partial handling is
 *                    harmless when redirected, and --no-partials exists.
 *
 * Everything else — the sink fan-out, the pipeline wiring, the mode/plan
 * application — is the same code path as Linux, on purpose. If a bug is fixed
 * there it should apply here without a second thought.
 */
#define _POSIX_C_SOURCE 200809L   /* harmless no-op on mingw; keeps util.h happy */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include "capture.h"
#include "config.h"
#include "engine.h"
#include "lang.h"
#include "pipeline.h"
#include "plan.h"
#include "probe.h"
#include "sink.h"
#include "util.h"

/* Fallback only. The build passes -DOLAS2_VERSION from the Makefile
 * (VERSION) / CMake (PROJECT_VERSION); guarding this keeps the two from
 * colliding. Without the guard the unconditional #define silently
 * OVERRODE the -D and every binary reported the literal below no matter
 * what VERSION said, which makes the GitHub update check compare against
 * a version that was never built. */
#ifndef OLAS2_VERSION
#define OLAS2_VERSION     "2.0.1"
#endif
#define OLAS2_DEF_CONF    "olas2.conf"
#define OLAS2_DEF_MODEL   "models\\parakeet-tdt-0.6b-v3-q8_0.gguf"
#define OLAS2_DEF_WHISPER "models\\ggml-small-q8_0.bin"
#define OLAS2_DEF_VAD     "models\\ggml-silero-v5.1.2.bin"
#define OLAS2_DEF_NOTES   "olas2-transcript.txt"

/* 20 ms, not 50: every capture block waits up to one chunk before the VAD can
 * look at it, so the chunk size is pure added latency. Measured identical
 * output at 20/50/100 ms; 20 is the floor the capture layer accepts. */
#define OLAS2_DEF_CHUNK_MS 20

/* ------------------------------------------------------------------ stop -- */

/* volatile int, not LONG: it is handed to the pipeline as a
 * volatile int*, and reinterpreting a LONG through an int lvalue is
 * undefined behaviour under strict aliasing. LONG is int on Windows,
 * so the type costs nothing. */
static volatile int g_stop = 0;

/* Runs on a thread the OS creates, so it must do nothing but set the flag.
 * Calling into the pipeline from here would race the capture loop. */
static BOOL WINAPI console_ctrl_handler(DWORD type) {
    switch (type) {
        case CTRL_C_EVENT:
        case CTRL_BREAK_EVENT:
        case CTRL_CLOSE_EVENT:
        case CTRL_LOGOFF_EVENT:
        case CTRL_SHUTDOWN_EVENT:
            _InterlockedExchange((volatile long *)&g_stop, 1);
            return TRUE;
        default:
            return FALSE;
    }
}

static pipeline *g_active = NULL;

/* ------------------------------------------------------------ path utils -- */

/* Everything the program reads lives beside the executable: models, config,
 * transcript. Resolving against the working directory is what made the old
 * Olas-Win fail when started from build\ ; the launcher .bat hid it with a
 * `cd /d "%~dp0"`. Doing it properly here means the exe works from anywhere. */
static void exe_dir(char *out, size_t out_sz) {
    char buf[MAX_PATH] = {0};
    const DWORD n = GetModuleFileNameA(NULL, buf, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) { olas_strlcpy(out, ".", out_sz); return; }
    char *slash = strrchr(buf, '\\');
    if (!slash) slash = strrchr(buf, '/');
    if (!slash) { olas_strlcpy(out, ".", out_sz); return; }
    *slash = '\0';
    olas_strlcpy(out, buf, out_sz);
}

/* Absolute paths and UNC paths are returned untouched, so an explicit -m wins. */
static void beside_exe(const char *rel, char *out, size_t out_sz) {
    if (!rel || !*rel) { if (out_sz) out[0] = '\0'; return; }
    if ((rel[0] && rel[1] == ':') ||
        (rel[0] == '\\' && rel[1] == '\\') ||
        (rel[0] == '/' && rel[1] == '/')) {
        olas_strlcpy(out, rel, out_sz);
        return;
    }
    char dir[MAX_PATH];
    exe_dir(dir, sizeof dir);
    snprintf(out, out_sz, "%s\\%s", dir, rel);
}

/* 0 = exists and is a file, 1 = exists but is a directory, 2 = missing. */
static int path_state(const char *p) {
    const DWORD a = GetFileAttributesA(p);
    if (a == INVALID_FILE_ATTRIBUTES) return 2;
    return (a & FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0;
}

/* ----------------------------------------------------------------- usage -- */

static void usage(const char *prog) {
    printf(
"Olas2 %s \u2014 real-time multilingual speech-to-text (local, no cloud)\n"
"\n"
"usage: %s [options]\n"
"\n"
"input\n"
"  -d, --device NAME      audio source: 'system' (default, WASAPI loopback of\n"
"                         the default output), 'mic', or 'file:<path.wav>'\n"
"  -W, --wav PATH         transcribe a WAV file instead of live audio\n"
"      --list-devices     list output and input devices, then exit\n"
"\n"
"model\n"
"  -m, --model PATH       Parakeet model [%s]\n"
"      --vad-model PATH   Silero VAD model [%s]\n"
"                         pass \"-\" to use the energy gate instead\n"
"      --engine NAME      parakeet (default, 25 EU languages) or whisper\n"
"                         (99 languages, slower). Auto-switches to whisper if\n"
"                         --language names something Parakeet lacks.\n"
"  -l, --language CODE    print only this language (es, en, ...); default all\n"
"      --list-languages   list supported languages, then exit\n"
"\n"
"output\n"
"  -t, --no-timestamps    do not print [HH:MM:SS]\n"
"      --no-lang-tag      do not print [spa]/[eng]\n"
"      --audio-time       timestamps as offset into the session\n"
"      --no-partials      only print finished lines\n"
"  -n, --notes PATH       also append the transcript here [%s]\n"
"      --no-notes         do not write a transcript file\n"
"  -v, --verbose          per-utterance latency on stderr\n"
"\n"
"hardware\n"
"  -T, --threads N        0 = from the performance mode (default)\n"
"      --mode NAME        potato | normal (default) | max\n"
"      --cores N          affinity budget; 0 disables pinning\n"
"      --diagnose         print the hardware probe and thread plan, then exit\n"
"\n"
"misc\n"
"  -c, --config PATH      config file [olas2.conf beside this exe]\n"
"      --write-config     write a commented template there and exit\n"
"  -q, --chunk-ms MS      capture chunk, 20..1000 (default %d)\n"
"  -h, --help             this text\n"
"\n"
"Ctrl+C stops. The transcript file is kept.\n",
        OLAS2_VERSION, prog, OLAS2_DEF_MODEL, OLAS2_DEF_VAD, OLAS2_DEF_NOTES,
        OLAS2_DEF_CHUNK_MS);
}

/* ---------------------------------------------------------------- lists --- */

static int do_list_languages(void) {
    printf("Parakeet TDT 0.6B v3 (auto-detected, 25 European languages):\n  %s\n",
           olas_engine_ops_parakeet.languages());
    printf("\nLanguages with display tags:\n");
    for (size_t i = 0; i < olas_lang_count(); ++i) {
        const olas_lang_info *li = olas_lang_at(i);
        printf("  %-3s %-4s %-14s%s\n", li->iso1, li->iso2b, li->name,
               olas_lang_parakeet_supported(li->iso1) ? "" : "  (whisper only)");
    }
    return 0;
}

static int do_list_devices(void) {
    char buf[8192];
    buf[0] = '\0';
    const int n = olas_capture_list_devices(buf, sizeof buf);
    if (n == 0) {
        printf("could not enumerate audio devices.\n\n");
        printf("Check that the Windows Audio service is running and that at\n");
        printf("least one output device is enabled in Sound settings.\n");
        return 1;
    }
    printf("audio devices\n%s", buf);
    printf("\nSources this build can record:\n");
    printf("  system           WASAPI loopback of the default output (default)\n");
    printf("  mic              the default microphone\n");
    printf("  file:<path.wav>  a 16-bit PCM WAV\n");
    return 0;
}

/* ------------------------------------------------------------- diagnose --- */

static int do_diagnose(const olas_config *cfg, const char *config_path) {
    olas_hw hw;
    olas_probe(&hw);

    olas_plan plan;
    olas_plan_build(&plan, &hw, (olas_mode)cfg->mode,
                    cfg->threads > 0 ? cfg->threads : -1,
                    cfg->affinity_cores >= 0 ? cfg->affinity_cores : -1);

    /* Apply the plan to a copy of the config so the effective values can be
     * printed too. Without this the report shows what the MODE wants (silence
     * 400 / cap 2.5) rather than what the VAD runs after olas2.conf overrides
     * it -- which is exactly the misreading that made a correct config look
     * ignored on Linux. */
    olas_config effective = *cfg;
    olas_plan_apply(&plan, &effective);

    olas_probe_print(&hw, stdout);
    printf("\n");
    olas_plan_print(&plan, &hw, stdout);
    olas_plan_print_effective(&effective, stdout);

    const int st = path_state(config_path);
    printf("\nconfig file : %s (%s)\n", config_path,
           st == 0 ? "present" : st == 1 ? "IS A DIRECTORY" : "absent, defaults used");
    return 0;
}

/* ------------------------------------------------------------------ main -- */

int main(int argc, char **argv) {
    const char *device = NULL, *model = NULL, *vad_model = NULL;
    const char *notes_path = NULL;
    const char *wav = NULL, *engine_name = NULL;
    int chunk_ms = OLAS2_DEF_CHUNK_MS;
    int verbose = 0, diagnose = 0, list_devices = 0;
    int cli_mode = -1;          /* --mode wins over the config file */
    int list_langs = 0, no_notes = 0, no_partials = 0, write_config = 0;
    int no_timestamps = 0, no_lang_tag = 0, audio_time = 0;
    int force_threads = 0, force_cores = -1;

    olas_config cfg;
    olas_config_defaults(&cfg);

    /* The config path defaults to beside the exe, not to the working
     * directory. $OLAS2_CONFIG, if set, is taken exactly as given. */
    static char config_buf[MAX_PATH * 2];
    beside_exe(OLAS2_DEF_CONF, config_buf, sizeof config_buf);
    const char *config_path = config_buf;
    const char *env_cfg = getenv("OLAS2_CONFIG");
    if (env_cfg && *env_cfg) config_path = env_cfg;

    /* Pre-scan -c so the chosen file is loaded before anything reads config. */
    for (int i = 1; i < argc; ++i) {
        if ((!strcmp(argv[i], "-c") || !strcmp(argv[i], "--config")) && i + 1 < argc) {
            config_path = argv[i + 1];
            break;
        }
        if (!strncmp(argv[i], "--config=", 9)) { config_path = argv[i] + 9; break; }
    }

    /* Explicit matcher. Long forms are tried first so "--model=x" can be split
     * without a second pass. */
    for (int i = 1; i < argc; ++i) {
        const char *a = argv[i];
        const char *val = NULL;

        /* --name=value */
        if (!strncmp(a, "--", 2)) {
            const char *eq = strchr(a, '=');
            if (eq) {
                static char keybuf[64];
                const size_t klen = (size_t)(eq - a);
                if (klen < sizeof keybuf) {
                    memcpy(keybuf, a, klen);
                    keybuf[klen] = '\0';
                    a = keybuf;
                    val = eq + 1;
                }
            }
        }

        /* Anything that needs an argument. */
        #define NEED() do {                                            \
            if (!val) {                                                \
                if (i + 1 >= argc) {                                   \
                    fprintf(stderr, "%s requires an argument\n", a);    \
                    return 1;                                          \
                }                                                      \
                val = argv[++i];                                       \
            }                                                          \
        } while (0)

        if (!strcmp(a, "-h") || !strcmp(a, "--help")) { usage(argv[0]); return 0; }
        else if (!strcmp(a, "-d") || !strcmp(a, "--device"))   { NEED(); device = val; }
        else if (!strcmp(a, "-W") || !strcmp(a, "--wav"))      { NEED(); wav = val; }
        else if (!strcmp(a, "-m") || !strcmp(a, "--model"))    { NEED(); model = val; }
        else if (!strcmp(a, "--vad-model"))                    { NEED(); vad_model = val; }
        else if (!strcmp(a, "--engine"))                       { NEED(); engine_name = val; }
        else if (!strcmp(a, "-l") || !strcmp(a, "--language")) {
            NEED();
            char canon[OLAS_LANG_CODE_MAX];
            const char *v = val;
            if (olas_lang_canon(val, canon) == 0) v = canon;
            olas_strlcpy(cfg.lang_filter, v, sizeof cfg.lang_filter);
        }
        else if (!strcmp(a, "-t") || !strcmp(a, "--no-timestamps")) { no_timestamps = 1; }
        else if (!strcmp(a, "--no-lang-tag"))   { no_lang_tag = 1; }
        else if (!strcmp(a, "--audio-time"))    { audio_time = 1; }
        else if (!strcmp(a, "--no-partials"))   { no_partials = 1; }
        else if (!strcmp(a, "-n") || !strcmp(a, "--notes"))   { NEED(); notes_path = val; }
        else if (!strcmp(a, "--no-notes"))      { no_notes = 1; }
        else if (!strcmp(a, "-v") || !strcmp(a, "--verbose")) { verbose = 1; }
        else if (!strcmp(a, "-c") || !strcmp(a, "--config"))  { NEED(); config_path = val; }
        else if (!strcmp(a, "-q") || !strcmp(a, "--chunk-ms")) {
            NEED();
            if (olas_parse_int(val, &chunk_ms) != 0) {
                fprintf(stderr, "invalid --chunk-ms\n"); return 1;
            }
        }
        else if (!strcmp(a, "-T") || !strcmp(a, "--threads")) {
            NEED();
            if (olas_parse_int(val, &force_threads) != 0 || force_threads < 0) {
                fprintf(stderr, "invalid --threads\n"); return 1;
            }
        }
        else if (!strcmp(a, "--cores")) {
            NEED();
            if (olas_parse_int(val, &force_cores) != 0 || force_cores < 0) {
                fprintf(stderr, "invalid --cores\n"); return 1;
            }
        }
        else if (!strcmp(a, "--mode")) {
            NEED();
            cli_mode = (int)olas_mode_from_str(val, OLAS_MODE_NORMAL);
        }
        else if (!strcmp(a, "--list-devices"))   { list_devices = 1; }
        else if (!strcmp(a, "--list-languages")) { list_langs = 1; }
        else if (!strcmp(a, "--diagnose"))       { diagnose = 1; }
        else if (!strcmp(a, "--write-config"))   { write_config = 1; }
        else {
            fprintf(stderr, "unknown option: %s\n\n", argv[i]);
            usage(argv[0]);
            return 1;
        }
        #undef NEED
    }

    if (write_config) {
        /* Say so plainly when the target is a directory: fopen() would fail
         * with "Permission denied" and the reason would be invisible. */
        const int st = path_state(config_path);
        if (st == 1) {
            fprintf(stderr, "olas2: %s is a directory, not a file\n", config_path);
            return 1;
        }
        if (olas_config_write_template(config_path) != 0) {
            fprintf(stderr, "olas2: cannot write %s\n", config_path);
            return 1;
        }
        printf("wrote %s\n", config_path);
        return 0;
    }

    /* ---- load config, THEN re-apply every flag ----
     *
     * olas_config_load() fills the whole struct, so anything set before it is
     * silently discarded. Olas2 lost --mode this way once and every mode
     * reported "normal", which made all the per-mode measurements look
     * identical. The rule is: parse into locals, apply after the load. */
    if (olas_config_load(&cfg, config_path) < 0)
        fprintf(stderr, "olas2: cannot read %s; using defaults\n", config_path);

    if (cli_mode >= 0)         cfg.mode = cli_mode;
    if (force_threads > 0)     cfg.threads = force_threads;
    if (force_cores >= 0)      cfg.affinity_cores = force_cores;
    if (no_timestamps)         cfg.show_timestamps = 0;
    if (no_lang_tag)           cfg.show_lang_tag = 0;
    if (audio_time)            cfg.timestamp_style = 1;
    if (no_partials)           cfg.show_partials = 0;
    if (engine_name)           olas_strlcpy(cfg.engine, engine_name, sizeof cfg.engine);
    if (chunk_ms < 20)   chunk_ms = 20;
    if (chunk_ms > 1000) chunk_ms = 1000;

    if (list_langs)   return do_list_languages();
    if (list_devices) return do_list_devices();
    if (diagnose)     return do_diagnose(&cfg, config_path);

    /* ---- hardware probe + plan ---- */
    olas_hw hw;
    olas_probe(&hw);

    olas_plan plan;
    olas_plan_build(&plan, &hw, (olas_mode)cfg.mode,
                    cfg.threads > 0 ? cfg.threads : -1,
                    cfg.affinity_cores >= 0 ? cfg.affinity_cores : -1);
    olas_plan_apply(&plan, &cfg);

    /* ---- engine ---- */
    char err[512] = {0};
    const olas_engine_ops *ops =
        olas_engine_pick(cfg.engine, cfg.lang_filter, err, sizeof err);
    if (!ops) {
        fprintf(stderr, "olas2: %s\n", err[0] ? err : "no usable engine");
        return 1;
    }

    /* Model path: explicit, or the default for the chosen engine, resolved
     * beside the exe. */
    static char model_buf[MAX_PATH * 2];
    if (model) {
        beside_exe(model, model_buf, sizeof model_buf);
    } else {
        beside_exe(!strcmp(ops->name, "parakeet") ? OLAS2_DEF_MODEL
                                                  : OLAS2_DEF_WHISPER,
                   model_buf, sizeof model_buf);
    }

    switch (path_state(model_buf)) {
        case 2:
            fprintf(stderr,
                    "olas2: model not found: %s\n"
                    "olas2: run tools\\fetch-models.ps1, or pass --model PATH\n",
                    model_buf);
            return 1;
        case 1:
            fprintf(stderr, "olas2: %s is a directory; --model wants a file\n",
                    model_buf);
            return 1;
        default:
            break;
    }

    /* ---- VAD model, optional ----
     * A missing Silero file is not fatal: the pipeline falls back to the
     * energy gate and says so. Refusing to start would be worse, because the
     * energy gate is fine on a quiet room. */
    static char vad_buf[MAX_PATH * 2];
    const char *vad_final = NULL;
    if (vad_model) {
        if (strcmp(vad_model, "-") != 0) {
            beside_exe(vad_model, vad_buf, sizeof vad_buf);
            vad_final = vad_buf;
        }
    } else {
        beside_exe(OLAS2_DEF_VAD, vad_buf, sizeof vad_buf);
        vad_final = vad_buf;
        if (path_state(vad_buf) != 0) {
            fprintf(stderr,
                    "olas2: VAD model not found (%s); using the energy gate\n",
                    vad_buf);
            vad_final = NULL;
        }
    }

    olas_engine_cfg ecfg;
    memset(&ecfg, 0, sizeof ecfg);
    ecfg.model_path  = model_buf;
    ecfg.enc_threads = plan.enc_threads;
    ecfg.dec_threads = plan.dec_threads;
    ecfg.language    = cfg.lang_filter;
    ecfg.no_context  = cfg.no_context;
    ecfg.verbose     = verbose;
    ecfg.digits_as_numerals = cfg.digits_as_numerals;

    fprintf(stderr, "olas2 %s \u2014 %s (cpu)\n", OLAS2_VERSION, ops->name);
    {
        char sum[256];
        olas_probe_summary(&hw, sum, sizeof sum);
        fprintf(stderr, "  %s\n", sum);
        fprintf(stderr, "  mode %s: %d thread(s), %d ms silence wait\n",
                olas_mode_name(plan.mode), plan.enc_threads,
                plan.vad_min_silence_ms);
    }

    /* ---- sinks ---- */
    olas_fanout fan;
    olas_fanout_init(&fan);

    olas_stdout_sink *out_sink =
        olas_stdout_sink_new(cfg.show_timestamps, cfg.show_lang_tag,
                             cfg.timestamp_style, cfg.show_partials, verbose);
    if (out_sink) {
        olas_sink s;
        olas_stdout_sink_vtable(out_sink, &s);
        olas_fanout_add(&fan, &s);
    }

    static char notes_buf[MAX_PATH * 2];
    const char *notes = NULL;
    if (notes_path) {
        beside_exe(notes_path, notes_buf, sizeof notes_buf);
        notes = notes_buf;
    } else if (!no_notes) {
        beside_exe(OLAS2_DEF_NOTES, notes_buf, sizeof notes_buf);
        notes = notes_buf;
    }

    olas_file_sink *file_sink = NULL;
    if (notes) {
        file_sink = olas_file_sink_new(notes, cfg.show_timestamps, cfg.show_lang_tag);
        if (file_sink) {
            olas_sink s;
            olas_file_sink_vtable(file_sink, &s);
            olas_fanout_add(&fan, &s);
            fprintf(stderr, "  transcript: %s\n", notes);
        } else {
            fprintf(stderr, "olas2: cannot write %s; continuing without a file\n",
                    notes);
        }
    }

    olas_sink sink;
    olas_fanout_vtable(&fan, &sink);

    /* ---- pipeline ---- */
    static char dev_buf[MAX_PATH * 3];
    const char *dev = device;
    if (wav) {
        snprintf(dev_buf, sizeof dev_buf, "file:%s", wav);
        dev = dev_buf;
    } else if (!dev) {
        dev = cfg.capture_input ? "mic" : "system";
    }

    pipeline_cfg pcfg;
    memset(&pcfg, 0, sizeof pcfg);
    pcfg.cfg       = &cfg;
    pcfg.ops       = ops;
    pcfg.ecfg      = &ecfg;
    pcfg.device    = dev;
    pcfg.vad_model = vad_final;
    pcfg.chunk_ms  = chunk_ms;
    pcfg.sink      = sink;
    pcfg.stop      = &g_stop;
    pcfg.verbose   = verbose;

    pipeline *pl = NULL;
    if (pipeline_create(&pl, &pcfg, err, sizeof err) != 0) {
        fprintf(stderr, "olas2: %s\n", err[0] ? err : "could not start");
        if (strstr(err, "model") || strstr(err, "models"))
            fprintf(stderr, "olas2: models come from tools\\fetch-models.ps1\n");
        olas_stdout_sink_free(out_sink);
        olas_file_sink_free(file_sink);
        return 1;
    }
    g_active = pl;

    /* Say which model loaded and from where.
     *
     * pipeline_create() opened the GGUF, so reaching here means it worked.
     * Printed on the console rather than the pane because this is the CLI front
     * end; the GUI prints the same line via olas_ui_post_status. Without it a
     * run that produces no lines is ambiguous between "no model" and "model
     * fine, nothing said yet". */
    fprintf(stderr, "olas2: model loaded: %s  (%s engine)\n",
            (ecfg.model_path && *ecfg.model_path) ? ecfg.model_path : "(none)",
            ops->name);

    SetConsoleCtrlHandler(console_ctrl_handler, TRUE);

    {
        /* Always name the source being recorded. A loopback program that
         * silently records the microphone is the worst failure it can have,
         * and printing the source makes it obvious. */
        const char *src = pipeline_capture_source(pl);
        fprintf(stderr, "  source   : %s\n", (src && *src) ? src : "(unknown)");
        if (src && !strstr(src, "loopback") && strcmp(src, "(file)") != 0)
            fprintf(stderr,
                    "  WARNING  : this does not look like a loopback output. "
                    "If you wanted system audio, use --list-devices and check "
                    "the default output device.\n");
    }
    fprintf(stderr, "  listening \u2014 Ctrl+C to stop\n\n");

    pipeline_run(pl, err, sizeof err);

    pipeline_stats st;
    pipeline_get_stats(pl, &st);

    if (st.dropped_utterances)
        fprintf(stderr,
                "\nolas2: warning: %llu utterance(s) dropped because decoding "
                "could not keep up. Use --mode max or a smaller model.\n",
                (unsigned long long)st.dropped_utterances);

    fprintf(stderr, "\nolas2: %llu line(s), %llu error(s)\n",
            (unsigned long long)st.lines, (unsigned long long)st.errors);
    if (notes) fprintf(stderr, "olas2: transcript kept in %s\n", notes);

    g_active = NULL;
    pipeline_destroy(pl);
    olas_stdout_sink_free(out_sink);
    olas_file_sink_free(file_sink);
    SetConsoleCtrlHandler(console_ctrl_handler, FALSE);
    return 0;
}
