/* main_cli.c — Olas2 command-line front end.
 *
 * All transcription logic lives in engine/pipeline.c, which the GTK UI also
 * uses, so the terminal and the window cannot disagree about how audio is
 * segmented or decoded. This file only parses arguments, prints, and forwards
 * Ctrl+C.
 */
#define _POSIX_C_SOURCE 200809L

#include "capture.h"
#include "config.h"
#include "engine.h"
#include "lang.h"
#include "pipeline.h"
#include "update.h"
#include "plan.h"
#include "probe.h"
#include "sink.h"
#include "util.h"

#include <errno.h>
#include <getopt.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <unistd.h>

/* Fallback only. The build passes -DOLAS2_VERSION from the Makefile
 * (VERSION) / CMake (PROJECT_VERSION); guarding this keeps the two from
 * colliding. Without the guard the unconditional #define silently
 * OVERRODE the -D and every binary reported the literal below no matter
 * what VERSION said, which makes the GitHub update check compare against
 * a version that was never built. */
#ifndef OLAS2_VERSION
#define OLAS2_VERSION   "2.0.1"
#endif
#define OLAS2_DEF_CONF  "olas2.conf"
#define OLAS2_DEF_MODEL "models/parakeet-tdt-0.6b-v3-q8_0.gguf"
#define OLAS2_DEF_WHISPER "models/ggml-small-q8_0.bin"
#define OLAS2_DEF_VAD   "models/ggml-silero-v5.1.2.bin"
#define OLAS2_DEF_NOTES "olas2-transcript.txt"


static volatile sig_atomic_t g_stop = 0;
static void on_signal(int sig) { (void)sig; g_stop = 1; }


/* One line on stderr, never blocking and never a dialog.
 *
 * The CLI runs in a terminal where the user is already watching output, so a
 * modal prompt would be intrusive and impossible to script around. Print the
 * release and how to get it, then carry on transcribing.
 *
 * Every guard from core/update.h applies: only a strictly newer release, and
 * only if this exact tag was not already dismissed. */
static void offer_update(void) {
    olas_update_info u = olas_update_check(3000);
    if (!u.completed || !u.outdated) return;
    if (olas_update_dismissed(u.tag)) return;

    fprintf(stderr,
            "\n  UPDATE   : Olas2 %s is available (you have %s)\n"
            "             %s\n"
            "             Silence this with: --no-update-check\n\n",
            u.tag, olas_update_local_version(), u.url);
}

static void install_signals(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sa.sa_flags = 0;                 /* no SA_RESTART: pa_simple_read must EINTR */
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT,  &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
}

static void usage(const char *prog) {
    printf(
"Olas2 %s \u2014 real-time multilingual speech-to-text (local, no cloud)\n"
"\n"
"usage: %s [options]\n"
"\n"
#ifdef __APPLE__
"input\n"
"  -d, --device NAME      capture device to listen on\n"
"                         (default: a loopback device such as BlackHole, so\n"
"                         Olas2 hears what this Mac is playing)\n"
"                         auto:input  = the microphone instead\n"
"  -W, --wav PATH         transcribe a WAV file instead of live audio\n"
"      --list-devices     list capture devices and exit\n"
"      --no-update-check  do not check GitHub for a newer release\n"
#else
"input\n"
"  -d, --device NAME      monitor source to listen on\n"
"                         (default: the default sink's monitor)\n"
"  -W, --wav PATH         transcribe a WAV file instead of live audio\n"
"      --list-devices     list capturable monitor sources and exit\n"
#endif
"\n"
"model\n"
"  -m, --model PATH       Parakeet model [%s]\n"
"      --vad-model PATH   Silero VAD model [%s]\n"
"                         pass \"-\" to use the energy gate instead\n"
"      --engine NAME      parakeet (default, 25 EU languages) or whisper\n"
"                         (99 languages, slower). Auto-switches to whisper if\n"
"                         --language names something Parakeet lacks.\n"
"  -l, --language CODE    print only this language (es, en, ...); default all\n"
"      --list-languages   list supported languages and exit\n"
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
"  -c, --config PATH      config file [%s]\n"
"      --write-config     write a commented template to that path and exit\n"
"  -q, --chunk-ms MS      capture chunk, 20..1000 (default 50)\n"
"      --gtk              open the window instead of using the terminal\n"
"  -h, --help             this text\n"
"\n"
"Ctrl+C stops. The transcript file is kept.\n",
        OLAS2_VERSION, prog, OLAS2_DEF_MODEL, OLAS2_DEF_VAD, OLAS2_DEF_NOTES,
        OLAS2_DEF_CONF);
}

/* Kill the pipeline as soon as a signal lands, so Ctrl+C does not have to wait
 * for the current utterance to finish decoding. */
static pipeline *g_active = NULL;
static void stop_pipeline(void) {
    if (g_active) pipeline_stop(g_active);
}
static void signal_watcher(int sig) {
    (void)sig;
    g_stop = 1;
    stop_pipeline();
}

int main(int argc, char **argv) {
    const char *device = NULL, *model = NULL, *vad_model = NULL;
    const char *notes_path = NULL, *config_path = OLAS2_DEF_CONF;
    const char *wav = NULL, *engine_name = NULL;
    /* 20 ms, not 50: every capture block waits up to one chunk before the
     * VAD can look at it, so the chunk size is pure added latency.
     * Measured identical output at 20/50/100 ms; 20 is the floor the capture
     * layer accepts. */
    int chunk_ms = 20, verbose = 0, diagnose = 0, list_devices = 0, no_update_check = 0;
    int cli_mode = -1;          /* --mode wins over the config file */
    int list_langs = 0, no_notes = 0, no_partials = 0, write_config = 0;

    olas_config cfg;
    olas_config_defaults(&cfg);

    /* Pre-scan -c so the chosen file is loaded before anything reads config. */
    for (int i = 1; i < argc; ++i) {
        if ((!strcmp(argv[i], "-c") || !strcmp(argv[i], "--config")) && i + 1 < argc) {
            config_path = argv[i + 1];
            break;
        }
        if (!strncmp(argv[i], "--config=", 9)) { config_path = argv[i] + 9; break; }
    }

    enum {
        O_LIST_DEV = 1000, O_VAD_MODEL, O_ENGINE, O_LIST_LANG, O_NO_TAG,
        O_AUDIO_TIME, O_NO_PARTIALS, O_NO_NOTES, O_CORES, O_MODE,
        O_DIAGNOSE, O_WRITE_CFG, O_GTK, O_NO_UPDATE
    };
    static struct option lo[] = {
        {"device",         required_argument, 0, 'd'},
        {"wav",            required_argument, 0, 'W'},
        {"list-devices",   no_argument,       0, O_LIST_DEV},
        {"no-update-check", no_argument,      0, O_NO_UPDATE},
        {"model",          required_argument, 0, 'm'},
        {"vad-model",      required_argument, 0, O_VAD_MODEL},
        {"engine",         required_argument, 0, O_ENGINE},
        {"language",       required_argument, 0, 'l'},
        {"list-languages", no_argument,       0, O_LIST_LANG},
        {"no-timestamps",  no_argument,       0, 't'},
        {"no-lang-tag",    no_argument,       0, O_NO_TAG},
        {"audio-time",     no_argument,       0, O_AUDIO_TIME},
        {"no-partials",    no_argument,       0, O_NO_PARTIALS},
        {"notes",          required_argument, 0, 'n'},
        {"no-notes",       no_argument,       0, O_NO_NOTES},
        {"verbose",        no_argument,       0, 'v'},
        {"threads",        required_argument, 0, 'T'},
        {"mode",           required_argument, 0, O_MODE},
        {"cores",          required_argument, 0, O_CORES},
        {"diagnose",       no_argument,       0, O_DIAGNOSE},
        {"config",         required_argument, 0, 'c'},
        {"write-config",   no_argument,       0, O_WRITE_CFG},
        {"chunk-ms",       required_argument, 0, 'q'},
        {"gtk",            no_argument,       0, O_GTK},
        {"help",           no_argument,       0, 'h'},
        {0, 0, 0, 0}
    };

    int opt;
    while ((opt = getopt_long(argc, argv, "d:m:l:tn:vtT:gc:q:hW:", lo, NULL)) != -1) {
        switch (opt) {
            case 'd': device = optarg; break;
            case 'W': wav = optarg; break;
            case 'm': model = optarg; break;
            case 'l': {
                char canon[OLAS_LANG_CODE_MAX];
                const char *v = optarg;
                if (olas_lang_canon(optarg, canon) == 0) v = canon;
                olas_strlcpy(cfg.lang_filter, v, sizeof cfg.lang_filter);
                break;
            }
            case 't': cfg.show_timestamps = 0; break;
            case 'n': notes_path = optarg; break;
            case 'v': verbose = 1; break;
            case 'T': cfg.threads = atoi(optarg); break;
            case 'c': config_path = optarg; break;
            case 'q': chunk_ms = atoi(optarg); break;
            case 'h': usage(argv[0]); return 0;

            case O_LIST_DEV:   list_devices = 1; break;
            case O_NO_UPDATE:  no_update_check = 1; break;
            case O_VAD_MODEL:  vad_model = optarg; break;
            case O_ENGINE:     engine_name = optarg; break;
            case O_LIST_LANG:  list_langs = 1; break;
            case O_NO_TAG:     cfg.show_lang_tag = 0; break;
            case O_AUDIO_TIME: cfg.timestamp_style = 1; break;
            case O_NO_PARTIALS: no_partials = 1; break;
            case O_NO_NOTES:   no_notes = 1; break;
            case O_CORES:      cfg.affinity_cores = atoi(optarg); break;
            case O_MODE:       cli_mode = (int)olas_mode_from_str(optarg, OLAS_MODE_NORMAL); break;
            case O_DIAGNOSE:   diagnose = 1; break;
            case O_WRITE_CFG:  write_config = 1; break;
            case O_GTK:        /* handled by the launcher script */ break;
            default: usage(argv[0]); return 1;
        }
    }

    if (write_config) {
        if (olas_config_write_template(config_path) != 0) {
            fprintf(stderr, "olas2: cannot write %s: %s\n", config_path,
                    strerror(errno));
            return 1;
        }
        printf("wrote %s\n", config_path);
        return 0;
    }

    if (olas_config_load(&cfg, config_path) < 0)
        fprintf(stderr, "olas2: cannot read %s (%s); using defaults\n",
                config_path, strerror(errno));

    if (cli_mode >= 0) cfg.mode = cli_mode;   /* flag beats file */
    if (no_partials) cfg.show_partials = 0;
    if (engine_name) olas_strlcpy(cfg.engine, engine_name, sizeof cfg.engine);
    if (chunk_ms < 20)   chunk_ms = 20;
    if (chunk_ms > 1000) chunk_ms = 1000;

    if (list_langs) {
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

    if (list_devices) {
        char buf[8192];
        const int n = olas_capture_list_devices(buf, sizeof buf);
        if (n < 0) {
            fprintf(stderr, "olas2: cannot query Core Audio devices.\n");
            return 1;
        }
        if (n == 0) {
            printf("no capture devices found.\n\n");
            printf("Core Audio reported no input devices. Check that a\n");
            printf("microphone or virtual loopback device is present.\n");
            printf("For system audio install BlackHole:\n");
            printf("  brew install --cask blackhole-2ch\n");
        } else {
            printf("capture devices (pass a name to --device):\n%s\n", buf);
            printf("%d device(s)\n", n);
            printf("\nTo transcribe system audio, install BlackHole and route\n");
            printf("output through it:  brew install --cask blackhole-2ch\n");
        }
        return 0;
    }

    /* ---- hardware probe + plan ---- */
    olas_hw hw;
    olas_probe(&hw);

    olas_plan plan;
    olas_plan_build(&plan, &hw, (olas_mode)cfg.mode,
                    cfg.threads > 0 ? cfg.threads : -1,
                    cfg.affinity_cores >= 0 ? cfg.affinity_cores : -1);
    olas_plan_apply(&plan, &cfg);

    if (diagnose) {
        olas_probe_print(&hw, stdout);
        printf("\n");
        olas_plan_print(&plan, &hw, stdout);
        olas_plan_print_effective(&cfg, stdout);
        printf("\nconfig file: %s (%s)\n", config_path,
               access(config_path, R_OK) == 0 ? "present" : "absent, defaults used");
        return 0;
    }

    /* ---- engine ---- */
    const olas_engine_ops *ops = olas_engine_pick(cfg.engine, cfg.lang_filter, NULL, 0);
    if (!ops) {
        fprintf(stderr, "olas2: no usable engine ('%s')\n", cfg.engine);
        return 1;
    }

    const char *model_path = model;
    if (!model_path)
        model_path = !strcmp(ops->name, "parakeet") ? OLAS2_DEF_MODEL : OLAS2_DEF_WHISPER;

    /* Models live at the repository root; the binary is usually started from
     * this directory. Resolve rather than assume the CWD. */
    static char model_buf[PATH_MAX];
    model_path = olas_resolve_asset(model_path, model_buf, sizeof model_buf);

    if (access(model_path, R_OK) != 0) {
        fprintf(stderr,
                "olas2: model not found: %s\n"
                "olas2: run ./tools/fetch-models.sh, or pass --model PATH\n",
                model_path);
        return 1;
    }

    olas_engine_cfg ecfg;
    memset(&ecfg, 0, sizeof ecfg);
    ecfg.model_path  = model_path;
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

    static olas_stdout_sink *out_sink;
    out_sink = olas_stdout_sink_new(cfg.show_timestamps, cfg.show_lang_tag,
                                    cfg.timestamp_style, cfg.show_partials,
                                    verbose);
    if (out_sink) {
        olas_sink s;
        olas_stdout_sink_vtable(out_sink, &s);
        olas_fanout_add(&fan, &s);
    }

    static olas_file_sink *file_sink;
    const char *notes = notes_path ? notes_path
                                   : (no_notes ? NULL : OLAS2_DEF_NOTES);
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
    static char devbuf[1024];
    const char *dev = device;
    if (wav) {
        snprintf(devbuf, sizeof devbuf, "file:%s", wav);
        dev = devbuf;
    }

    pipeline_cfg pcfg;
    memset(&pcfg, 0, sizeof pcfg);
    pcfg.cfg       = &cfg;
    pcfg.ops       = ops;
    pcfg.ecfg      = &ecfg;
    pcfg.device    = dev;
    {
        static char vad_buf[PATH_MAX];
        pcfg.vad_model = olas_resolve_asset(vad_model ? vad_model : OLAS2_DEF_VAD,
                                           vad_buf, sizeof vad_buf);
    }
    pcfg.chunk_ms  = chunk_ms;
    pcfg.sink      = sink;
    pcfg.stop      = &g_stop;
    pcfg.verbose   = verbose;

    pipeline *pl = NULL;
    char err[512] = {0};
    if (pipeline_create(&pl, &pcfg, err, sizeof err) != 0) {
        fprintf(stderr, "olas2: %s\n", err);
        if (strstr(err, "model") || strstr(err, "models"))
            fprintf(stderr, "olas2: models come from ./tools/fetch-models.sh\n");
        return 1;
    }
    g_active = pl;

    /* A successful open can still carry a warning in `err` — on macOS the
     * capture layer uses that channel to say it fell back to the microphone
     * because no loopback device is installed. Print it before anything else,
     * since it changes what the transcript means. */
    if (err[0])
        fprintf(stderr, "  WARNING  : %s\n", err);

    /* Non-blocking one-liner; silent when up to date. */
    if (!no_update_check) offer_update();

    install_signals();
    signal(SIGINT, signal_watcher);
    signal(SIGTERM, signal_watcher);

    /* Name the model that actually loaded, from pipeline_create().
     *
     * Without this, a run that prints no transcript lines is ambiguous
     * between "no model" and "model fine, nothing said yet" - two very
     * different fixes. Same line the GUI panes show. */
    fprintf(stderr, "  model    : %s  (%s engine)\n",
            (ecfg.model_path && *ecfg.model_path) ? ecfg.model_path : "(none)",
            ops->name);

    {
        /* Always say which device is being recorded. A monitor-capture program
         * that silently records the microphone is the worst failure it can
         * have, and printing the source makes it obvious. */
        const char *src = pipeline_capture_source(pl);
        fprintf(stderr, "  source   : %s\n", src && *src ? src : "(unknown)");
        /* Core Audio device names carry no "monitor" convention to sniff, so
         * ask the backend directly whether it opened a microphone. */
        if (pipeline_capture_is_input(pl))
            fprintf(stderr,
                    "  WARNING  : recording an INPUT device, so Olas2 hears the "
                    "room rather than what this Mac is playing. To capture "
                    "system audio, install BlackHole (brew install "
                    "blackhole-2ch) and route output through it.\n");
    }
    fprintf(stderr, "  listening \u2014 Ctrl+C to stop\n\n");

    pipeline_run(pl, err, sizeof err);

    pipeline_stats st;
    pipeline_get_stats(pl, &st);

    if (st.dropped_utterances)
        fprintf(stderr,
                "\nolas2: warning: %llu utterance(s) dropped because decoding "
                "could not keep up. Use a smaller model or more threads.\n",
                (unsigned long long)st.dropped_utterances);

    fprintf(stderr, "\nolas2: %llu line(s), %llu error(s)\n",
            (unsigned long long)st.lines, (unsigned long long)st.errors);
    if (notes) fprintf(stderr, "olas2: transcript kept in %s\n", notes);

    g_active = NULL;
    pipeline_destroy(pl);
    olas_stdout_sink_free(out_sink);
    olas_file_sink_free(file_sink);
    return 0;
}
