// main_win.cpp — Olas2 for Windows: entry point, CLI, wiring.
//
// All transcription logic lives in engine/pipeline.c, which the CLI front end
// (olas2c) also uses, so the window and the terminal cannot disagree about how
// audio is segmented or decoded. This file parses arguments, opens the window,
// and runs the worker thread that owns the pipeline.
//
// THE RECONFIGURE RULE — the one thing to understand here
// ------------------------------------------------------
// Changing the audio source or the performance mode means throwing away the
// engine and building a new one: the thread count is fixed when a Parakeet
// context is loaded, so it cannot be changed in place.
//
// Destroying a pipeline joins its decode thread, so it is only legal from the
// thread that owns that pipeline. Doing it from the UI thread crashed in the
// GTK front end — pipeline_destroy() joined a thread the worker was still
// using. So:
//
//   UI thread      sets g_req_source / g_req_mode and wakes the worker
//   worker thread  sees the request, destroys the old pipeline, builds a new
//                  one, and carries on
//
// The UI callbacks below therefore do nothing but record a request. That is not
// over-caution; it is the difference between a mode switch and a use-after-free.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "capture.h"
#include "capture_wasapi.h"
#include "config.h"
#include "engine.h"
#include "lang.h"
#include "pipeline.h"
#include "plan.h"
#include "probe.h"
#include "sink.h"
#include "util.h"
#include "win32_ui.h"

#include "update_check.h"
#include "update.h"

// ---------------------------------------------------------------- defaults --

// OLAS2_VERSION falls back to "dev" so a build without the CMake definitions
// still compiles. CMakeLists passes the real version.
#ifndef OLAS2_VERSION
#define OLAS2_VERSION "dev"
#endif

// Model names match what tools/fetch-models.ps1 downloads and what the Linux
// build ships. A mismatch here is the classic "failed to initialise" bug: the
// exe looks for a filename the fetcher never wrote.
#define OLAS2_DEF_MODEL   "models\\parakeet-tdt-0.6b-v3-q8_0.gguf"
#define OLAS2_DEF_WHISPER "models\\ggml-small-q8_0.bin"
#define OLAS2_DEF_VAD     "models\\ggml-silero-v5.1.2.bin"
#define OLAS2_DEF_CONF    "olas2.conf"
#define OLAS2_DEF_NOTES   "olas2-transcript.txt"
#define OLAS2_VERBOSE_LOG "olas2-debug.log"

// ------------------------------------------------------------ path helpers --

// Everything the program reads lives beside the executable: models, the config,
// the transcript, the debug log. Resolving them against the *working directory*
// instead is what made Olas-Win fail with "Failed to initialise Moonshine" when
// run directly from build\ — it looked for models in build\models instead of
// the folder that has them. OLAS.bat hid the bug with a `cd /d "%~dp0"`.
static std::string exe_dir(void) {
    char buf[MAX_PATH] = {0};
    const DWORD n = GetModuleFileNameA(nullptr, buf, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return ".";
    std::string p(buf, n);
    const size_t slash = p.find_last_of("\\/");
    return (slash == std::string::npos) ? std::string(".") : p.substr(0, slash);
}

// "models\x.gguf" -> "<exe dir>\models\x.gguf". Absolute paths are returned
// untouched so an explicit -m always wins.
static std::string beside_exe(const std::string &rel) {
    if (rel.empty()) return rel;
    if (rel.size() >= 2 && rel[1] == ':') return rel;              // C:\...
    if (rel.size() >= 2 && (rel[0] == '\\' || rel[0] == '/')) return rel;  // UNC
    return exe_dir() + "\\" + rel;
}

static bool file_exists(const std::string &p) {
    const DWORD a = GetFileAttributesA(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

// ------------------------------------------------------------ CLI parsing --

// Windows has no getopt_long in the CRT, and pulling in a port of it for one
// file is worse than 60 lines of explicit matching. This also means a mistyped
// flag can produce a real error message rather than getopt's bare "?".
struct Options {
    std::string device;      // "" = auto (system output); "mic"; "file:<path>"
    std::string model;
    std::string vad_model;
    std::string engine;
    std::string notes;
    std::string config = beside_exe(OLAS2_DEF_CONF);
    int  mode      = -1;     // -1 = from config
    int  threads   = 0;      // 0 = from plan
    int  cores     = -1;     // -1 = from plan
    int  chunk_ms  = 20;     // see below
    bool verbose   = false;
    bool diagnose  = false;
    bool list_devs = false;
    bool list_langs = false;
    bool write_cfg = false;
    bool no_notes  = false;
    bool no_partials = false;
    bool no_update_check = false;
    bool want_help = false;
};

// 20 ms, not 50: every capture block waits up to one chunk before the VAD can
// look at it, so chunk size is pure added latency. Measured identical output at
// 20/50/100 ms, and 20 is the floor the capture layer accepts.
static const int DEF_CHUNK_MS = 20;

static void usage(const char *prog) {
    std::fprintf(stderr,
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
"                         (99 languages, slower)\n"
"  -l, --language CODE    show only this language (es, en, ...); default all\n"
"      --list-languages   list supported languages, then exit\n"
"\n"
"output\n"
"  -t, --no-timestamps    do not print [HH:MM:SS]\n"
"      --no-lang-tag      do not print [spa]/[eng]\n"
"      --no-partials      only finished lines\n"
"  -n, --notes PATH       also append the transcript here [%s]\n"
"      --no-notes         do not write a transcript file\n"
"  -v, --verbose          per-utterance latency in the status bar\n"
"\n"
"hardware\n"
"  -T, --threads N        0 = from the performance mode (default)\n"
"      --mode NAME        potato | normal (default) | max\n"
"      --cores N          affinity budget; 0 disables pinning\n"
"      --diagnose         print the hardware probe and thread plan, then exit\n"
"\n"
"misc\n"
"  -c, --config PATH      config file [olas2.conf]\n"
"      --write-config     write a commented template there and exit\n"
"  -q, --chunk-ms MS      capture chunk, 20..1000 (default %d)\n"
"      --no-update-check  do not contact GitHub at startup\n"
"  -h, --help             this text\n"
"\n"
"Closing the window stops transcription; the transcript file is kept.\n",
        OLAS2_VERSION, prog, OLAS2_DEF_MODEL, OLAS2_DEF_VAD, OLAS2_DEF_NOTES,
        DEF_CHUNK_MS);
}

static bool parse_int(const std::string &s, int &out) {
    if (s.empty()) return false;
    char *end = nullptr;
    const long v = std::strtol(s.c_str(), &end, 10);
    if (end == s.c_str() || *end != '\0') return false;
    out = (int)v;
    return true;
}

// Arguments arrive as UTF-16 from the shell. Converting once up front means the
// rest of the program deals in UTF-8 and never has to think about it again —
// and a Spanish or German path in -m works.
static std::vector<std::string> argv_to_utf8(int &argc_out) {
    int argc = 0;
    LPWSTR *wargv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::vector<std::string> out;
    if (!wargv) { argc_out = 0; return out; }
    out.reserve((size_t)argc);
    for (int i = 0; i < argc; ++i) {
        const int n = WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1,
                                          nullptr, 0, nullptr, nullptr);
        std::string s((size_t)(n > 0 ? n - 1 : 0), '\0');
        if (n > 0) WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, &s[0], n,
                                       nullptr, nullptr);
        out.push_back(std::move(s));
    }
    LocalFree(wargv);
    argc_out = argc;
    return out;
}

// --------------------------------------------------------------- runtime ----

static olas_config   g_cfg;
static std::string   g_cfg_path;
/* volatile int, not LONG: it is handed to the pipeline as a
 * volatile int*, and reinterpreting a LONG through an int lvalue is
 * undefined behaviour under strict aliasing. LONG is int on Windows,
 * so the type costs nothing. */
static volatile int g_stop = 0;          // Interlocked; read by the pipeline
static std::atomic<bool> g_quit{false};

// Reconfigure requests. Written by the UI thread, consumed by the worker.
// -1 means "nothing pending".
static std::atomic<int> g_req_source{-1};   // 0 = system output, 1 = mic
static std::atomic<int> g_req_mode{-1};     // olas_mode

static int      g_chunk_ms   = DEF_CHUNK_MS;
static bool     g_verbose    = false;
static bool     g_no_partials = false;
static std::string g_vad_model;
static std::string g_device;                // "" = system output
static uint64_t g_lines_written = 0;

// The worker owns these. The UI never touches them.
struct WorkCtx {
    const olas_engine_ops *ops = nullptr;
    olas_engine_cfg        ecfg{};
    pipeline_cfg           pcfg{};
    pipeline              *pipe = nullptr;
};

static WorkCtx g_work;

// --------------------------------------------------------------- UI sink ----

// The pipeline's sink: three thin forwards into the window's post functions.
// Every one of these is called on the DECODE thread, which is why win32_ui.cpp
// marshals with PostMessage instead of touching controls here.
static void sink_line(void *ctx, const char *lang, const char *text) {
    (void)ctx;
    olas_ui_post_line(lang, text);
}

static void sink_partial(void *ctx, const char *lang, const char *text) {
    (void)ctx;
    olas_ui_post_partial(lang, text);
}

static void sink_status(void *ctx, const char *msg) {
    (void)ctx;
    olas_ui_post_status(msg);
}

// Latency goes to the debug log only, never the transcript: it is a diagnostic,
// and putting it on screen would be a number nobody asked for.
static FILE *g_verbose_log = nullptr;

static void sink_latency(void *ctx, int64_t decode_ms, double audio_s, double rtf) {
    (void)ctx;
    if (!g_verbose_log) return;
    // Under the pipeline's own serialisation this is a single writer, but keep
    // it to one fprintf so a half-line cannot interleave with itself.
    std::fprintf(g_verbose_log, "decode %lld ms for %.2f s (rtf %.2f)\n",
                 (long long)decode_ms, audio_s, rtf);
    std::fflush(g_verbose_log);
}

static void make_ui_sink(olas_sink *s) {
    std::memset(s, 0, sizeof *s);
    s->on_line    = sink_line;
    s->on_partial = sink_partial;
    s->on_status  = sink_status;
    s->on_latency = sink_latency;
}

// ----------------------------------------------------- building a pipeline --

static void on_ui_source(int is_mic) {
    // Request only. See the note at the top of this file.
    g_req_source.store(is_mic ? 1 : 0);
    _InterlockedExchange((volatile long *)&g_stop, 1);
}

static void on_ui_mode(int mode) {
    g_req_mode.store(mode);
    g_cfg.mode = mode;
    _InterlockedExchange((volatile long *)&g_stop, 1);
}

static void on_ui_save(const char *text) {
    if (!text) return;
    const std::string path = beside_exe(OLAS2_DEF_NOTES);
    FILE *f = std::fopen(path.c_str(), "a");
    if (!f) {
        char msg[512];
        std::snprintf(msg, sizeof msg,
                      "could not write %s (is the folder writable?)", path.c_str());
        olas_ui_post_status(msg);
        return;
    }
    std::fputs(text, f);
    std::fclose(f);
    char msg[512];
    std::snprintf(msg, sizeof msg, "transcript appended to %s", path.c_str());
    olas_ui_post_status(msg);
}

// Build (or rebuild) the pipeline for the current config. Called on the worker
// thread, which is the only thread allowed to create or destroy one.
static pipeline *build_pipeline(const olas_engine_ops *ops,
                                olas_engine_cfg *ecfg,
                                pipeline_cfg *pcfg,
                                char *err, size_t err_sz) {
    olas_hw hw;

    /* The affinity clamp in olas_probe_platform() exists so the plan never
     * asks for more cores than the process may USE - right for thread counts,
     * wrong for the number we report. A freshly started process frequently
     * sees a 1-CPU mask for a moment, which made every mode print
     * "1 thread" and left the engine on a single core. Lift the restriction
     * BEFORE the probe, then let the plan's own clamp do its job.
     *
     * Only one probe: an earlier version probed once before lifting and again
     * after, which worked but doubled the work and read as a mistake. */
    {
        DWORD_PTR proc = 0, sys = 0;
        if (GetProcessAffinityMask(GetCurrentProcess(), &proc, &sys) && sys)
            SetProcessAffinityMask(GetCurrentProcess(), sys);
        olas_probe(&hw);
    }

    olas_plan plan;
    olas_plan_build(&plan, &hw, (olas_mode)g_cfg.mode,
                    g_cfg.threads > 0 ? g_cfg.threads : -1,
                    g_cfg.affinity_cores >= 0 ? g_cfg.affinity_cores : -1);
    // The plan fills in the mode's silence window, but only where the user has
    // not pinned it in the config file.
    olas_plan_apply(&plan, &g_cfg);

    ecfg->enc_threads = plan.enc_threads;
    ecfg->dec_threads = plan.dec_threads;
    ecfg->language    = g_cfg.lang_filter;
    ecfg->no_context  = g_cfg.no_context;
    ecfg->verbose     = g_verbose ? 1 : 0;
    ecfg->digits_as_numerals = g_cfg.digits_as_numerals;

    pcfg->cfg       = &g_cfg;
    pcfg->ops       = ops;
    pcfg->ecfg      = ecfg;
    pcfg->device    = g_device.empty() ? "system" : g_device.c_str();
    pcfg->vad_model = g_vad_model.empty() ? nullptr : g_vad_model.c_str();
    pcfg->chunk_ms  = g_chunk_ms;
    pcfg->stop      = &g_stop;
    pcfg->verbose   = g_verbose ? 1 : 0;

    olas_sink ui_sink;
    make_ui_sink(&ui_sink);
    pcfg->sink = ui_sink;

    pipeline *p = nullptr;
    if (pipeline_create(&p, pcfg, err, err_sz) != 0) return nullptr;

    // Say which MODEL loaded, before the device line.
    //
    // pipeline_create() is where the engine opens the GGUF, so reaching this
    // point means it loaded. Without a line here an empty pane is ambiguous:
    // "no model" and "model fine, nothing spoken yet" look identical on screen
    // and need completely different fixes. The path is included because the
    // usual failure is a model that exists but was not the one expected.
    {
        char mmsg[600];
        std::snprintf(mmsg, sizeof mmsg,
                      "model loaded: %s  (%s engine)",
                      (ecfg->model_path && *ecfg->model_path)
                          ? ecfg->model_path : "(none)",
                      ops->name);
        olas_ui_post_status(mmsg);
    }

    // Say which device is actually being recorded. "It works but listens to the
    // wrong thing" is the worst failure this program can have, and it is
    // invisible unless the source is named.
    const char *src = pipeline_capture_source(p);
    if (src && *src) {
        char msg[512];
        std::snprintf(msg, sizeof msg,
                      "listening to %s \u2014 mode %s, %d thread%s",
                      src, olas_mode_name(plan.mode), plan.enc_threads,
                      plan.enc_threads == 1 ? "" : "s");
        olas_ui_post_status(msg);
    }
    return p;
}

// The worker. Owns the pipeline for its whole life and is the only thread that
// destroys it.
static void worker_main(void) {
    char err[512] = {0};

    for (;;) {
        // Clear the wake flag before checking, so a request arriving during the
        // build below is not lost: the loop will see it on the next pass.
        /* _InterlockedExchange needs an exact-width pointer. g_stop is a
         * volatile int, which matches none of the overloads, so the other
         * four call sites in this file cast to (volatile long *). This one
         * was missing the cast. */
        _InterlockedExchange((volatile long *)&g_stop, 0);

        olas_sink ui_sink;
        make_ui_sink(&ui_sink);

        pipeline *p = build_pipeline(g_work.ops, &g_work.ecfg, &g_work.pcfg,
                                     err, sizeof err);
        if (!p) {
            /* A missing model is NOT retryable.
             *
             * The retry below exists because starting Olas2 before anything is
             * playing, or before the default playback device has initialised
             * after login, used to kill the worker permanently. Those conditions
             * fix themselves in a second or two. An absent or unreadable GGUF
             * does not: it fails identically every time, so retrying printed the
             * same error into the pane every 3 s for the life of the session.
             *
             * Report it once, with the actionable hint, and stop. The window
             * stays open and the Options menu still works, so the user can see
             * what is wrong and go fetch the model - nothing closes or crashes. */
            const bool model_problem =
                err[0] && (strstr(err, "model") || strstr(err, "Model"));
            if (model_problem) {
                char m[700];
                std::snprintf(m, sizeof m,
                              "%s \u2014 download the model once with "
                              "fetch-models.ps1, then restart Olas2",
                              err);
                olas_ui_post_status(m);
                break;
            }
            olas_ui_post_status(err[0] ? err : "could not open the audio pipeline");
            /* RETRY, do not exit.
             *
             * This used to `break`, which killed the worker for the rest of the
             * session. The commonest cause is not a broken system: it is
             * starting Olas2 while nothing is playing, or before the default
             * playback device has finished initialising after login. The user
             * then sees "no audio" once and the program silently stops
             * listening forever - exactly the reported bug.
             *
             * Olas2 must keep listening for as long as it is running. Sleep
             * before retrying so a genuinely absent device does not spin a
             * core, and abandon the retry only when the user asked to quit or
             * reconfigure. */
            for (int waited = 0; waited < 3000 && !g_quit.load(); waited += 100) {
                if (g_req_source.load() || g_req_mode.load()) break;
                Sleep(100);
            }
            continue;
        }
        g_work.pipe = p;

        pipeline_run(p, err, sizeof err);

        if (err[0] && !g_quit.load()) olas_ui_post_status(err);

        pipeline_destroy(p);
        g_work.pipe = nullptr;

        // Did we stop because the user asked for something, or because the
        // window closed / the device vanished? Only the first should loop.
        if (g_quit.load()) break;
        const int req_src  = g_req_source.exchange(-1);
        const int req_mode = g_req_mode.exchange(-1);
        if (req_src < 0 && req_mode < 0) break;

        if (req_src >= 0) {
            g_device = req_src ? "mic" : "system";
            olas_ui_post_status(req_src ? "switched to the microphone"
                                        : "switched to system audio");
        }
        if (req_mode >= 0) {
            g_cfg.mode = req_mode;
            olas_ui_post_status("performance mode changed \u2014 engine reloaded");
        }
        // Loop and rebuild with the new settings.
    }

    olas_ui_post_status("stopped");
}

// ------------------------------------------------------------- diagnostics --

static int do_list_devices(void) {
    char buf[8192];
    buf[0] = '\0';
    olas_capture_list_devices(buf, sizeof buf);
    std::printf("audio devices\n%s", buf);
    std::printf("\nSources this build can record:\n");
    std::printf("  system   WASAPI loopback of the default output (default)\n");
    std::printf("  mic      the default microphone%s\n",
                olas_capture_has_microphone() ? "" : "  (none detected)");
    std::printf("  file:<path.wav>   a 16-bit PCM WAV\n");
    return 0;
}

static int do_list_languages(void) {
    std::printf("Parakeet TDT 0.6B v3 (auto-detected, 25 European languages):\n  %s\n",
                olas_engine_ops_parakeet.languages());
    std::printf("\nLanguages with display tags:\n");
    for (size_t i = 0; i < olas_lang_count(); ++i) {
        const olas_lang_info *li = olas_lang_at(i);
        std::printf("  %-3s %-4s %-14s%s\n", li->iso1, li->iso2b, li->name,
                    olas_lang_parakeet_supported(li->iso1) ? "" : "  (whisper only)");
    }
    return 0;
}

static int do_diagnose(const Options &o) {
    olas_hw hw;
    olas_probe(&hw);

    olas_plan plan;
    olas_plan_build(&plan, &hw, (olas_mode)(o.mode >= 0 ? o.mode : g_cfg.mode),
                    o.threads > 0 ? o.threads : -1,
                    o.cores >= 0 ? o.cores : -1);

    olas_probe_print(&hw, stdout);
    std::printf("\n");
    olas_plan_print(&plan, &hw, stdout);
    std::printf("\nconfig file : %s (%s)\n", g_cfg_path.c_str(),
                file_exists(g_cfg_path) ? "present" : "absent, defaults used");
    std::printf("models      : %s\n", beside_exe(OLAS2_DEF_MODEL).c_str());
    return 0;
}

// ------------------------------------------------------------------- main ---

int main() {
    int argc = 0;
    std::vector<std::string> argv = argv_to_utf8(argc);

    Options o;

    // Pre-scan -c so the chosen file is loaded before anything reads config.
    for (int i = 1; i < argc; ++i) {
        if ((argv[i] == "-c" || argv[i] == "--config") && i + 1 < argc) {
            o.config = argv[i + 1];
            break;
        }
        if (argv[i].rfind("--config=", 0) == 0) { o.config = argv[i].substr(9); break; }
    }

    for (int i = 1; i < argc; ++i) {
        const std::string &a = argv[i];
        auto need = [&](const char *name) -> bool {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "%s requires an argument\n", name);
                return false;
            }
            return true;
        };

        if (a == "-h" || a == "--help") { o.want_help = true; }
        else if (a == "-d" || a == "--device") { if (!need("--device")) return 1; o.device = argv[++i]; }
        else if (a == "-W" || a == "--wav")    { if (!need("--wav")) return 1; o.device = "file:" + argv[++i]; }
        else if (a == "-m" || a == "--model")  { if (!need("--model")) return 1; o.model = argv[++i]; }
        else if (a == "--vad-model")           { if (!need("--vad-model")) return 1; o.vad_model = argv[++i]; }
        else if (a == "--engine")              { if (!need("--engine")) return 1; o.engine = argv[++i]; }
        else if (a == "-l" || a == "--language") {
            if (!need("--language")) return 1;
            char canon[OLAS_LANG_CODE_MAX];
            const char *v = argv[++i].c_str();
            if (olas_lang_canon(v, canon) == 0) v = canon;
            olas_strlcpy(g_cfg.lang_filter, v, sizeof g_cfg.lang_filter);
        }
        else if (a == "-n" || a == "--notes")  { if (!need("--notes")) return 1; o.notes = argv[++i]; }
        else if (a == "-c" || a == "--config") { if (!need("--config")) return 1; o.config = argv[++i]; }
        else if (a == "-q" || a == "--chunk-ms") {
            if (!need("--chunk-ms")) return 1;
            int v;
            if (!parse_int(argv[++i], v) || v < 20 || v > 1000) {
                std::fprintf(stderr, "invalid --chunk-ms (20..1000)\n"); return 1;
            }
            o.chunk_ms = v;
        }
        else if (a == "-T" || a == "--threads") {
            if (!need("--threads")) return 1;
            if (!parse_int(argv[++i], o.threads) || o.threads < 0) {
                std::fprintf(stderr, "invalid --threads\n"); return 1;
            }
        }
        else if (a == "--cores") {
            if (!need("--cores")) return 1;
            if (!parse_int(argv[++i], o.cores) || o.cores < 0) {
                std::fprintf(stderr, "invalid --cores\n"); return 1;
            }
        }
        else if (a == "--mode") {
            if (!need("--mode")) return 1;
            o.mode = (int)olas_mode_from_str(argv[++i].c_str(), OLAS_MODE_NORMAL);
        }
        else if (a == "-v" || a == "--verbose")    { o.verbose = true; }
        else if (a == "-t" || a == "--no-timestamps") { /* applied after load */ }
        else if (a == "--no-lang-tag")   { /* applied after load */ }
        else if (a == "--no-partials")   { o.no_partials = true; }
        else if (a == "--no-notes")      { o.no_notes = true; }
        else if (a == "--diagnose")      { o.diagnose = true; }
        else if (a == "--list-devices")  { o.list_devs = true; }
        else if (a == "--list-languages"){ o.list_langs = true; }
        else if (a == "--write-config")  { o.write_cfg = true; }
        else if (a == "--no-update-check") { o.no_update_check = true; }
        else {
            std::fprintf(stderr, "unknown option: %s\n\n", a.c_str());
            usage(argv[0].c_str());
            return 1;
        }
    }

    if (o.want_help) { usage(argv[0].c_str()); return 0; }

    // ---- config ----
    olas_config_defaults(&g_cfg);
    g_cfg_path = o.config.empty() ? beside_exe(OLAS2_DEF_CONF) : o.config;

    if (o.write_cfg) {
        if (olas_config_write_template(g_cfg_path.c_str()) != 0) {
            std::fprintf(stderr, "olas2: cannot write %s\n", g_cfg_path.c_str());
            return 1;
        }
        std::printf("wrote %s\n", g_cfg_path.c_str());
        return 0;
    }

    if (olas_config_load(&g_cfg, g_cfg_path.c_str()) < 0)
        std::fprintf(stderr, "olas2: cannot read %s; using defaults\n",
                     g_cfg_path.c_str());

    // Command-line flags beat the file. -l was applied above but the file may
    // have overwritten it, so put it back if it was given.
    for (int i = 1; i < argc; ++i) {
        if (argv[i] == "-l" || argv[i] == "--language") {
            if (i + 1 < argc) {
                char canon[OLAS_LANG_CODE_MAX];
                const char *v = argv[i + 1].c_str();
                if (olas_lang_canon(v, canon) == 0) v = canon;
                olas_strlcpy(g_cfg.lang_filter, v, sizeof g_cfg.lang_filter);
            }
            break;
        }
    }
    if (o.mode >= 0) g_cfg.mode = o.mode;
    if (o.threads > 0) g_cfg.threads = o.threads;
    if (o.cores >= 0) g_cfg.affinity_cores = o.cores;
    if (o.no_partials) g_cfg.show_partials = 0;
    if (o.verbose) g_verbose = true;
    g_no_partials = o.no_partials;
    g_chunk_ms = o.chunk_ms;
    if (!o.engine.empty()) olas_strlcpy(g_cfg.engine, o.engine.c_str(), sizeof g_cfg.engine);

    if (o.list_devs)    return do_list_devices();
    if (o.list_langs)   return do_list_languages();
    if (o.diagnose)     return do_diagnose(o);

    // ---- engine ----
    char err[512] = {0};
    /* Set when something is wrong enough that the worker must not run, but not
     * wrong enough to refuse to open a window. Read after olas_ui_init(). */
    std::string olas_ui_init_failure_notice;
    const olas_engine_ops *ops =
        olas_engine_pick(g_cfg.engine, g_cfg.lang_filter, err, sizeof err);
    if (!ops) {
        /* Same rule as the missing model below: never a dialog-and-exit.
         *
         * In practice this cannot fire - engine_pick always hands back
         * Parakeet, which is compiled in unconditionally - but if it ever
         * did, a message box followed by the process disappearing is exactly
         * the "it crashes on startup" experience this release is fixing.
         * Open the window with the reason instead. */
        std::fprintf(stderr, "olas2: %s\n", err[0] ? err : "no usable engine");
        std::string why = std::string("no usable speech engine: ") +
                          (err[0] ? err : "unknown reason") +
                          "  \u2014 check the engine setting in olas2.conf";
        olas_ui_init_failure_notice = why;
    }

    /* ops is null only in the impossible engine-pick case above. Everything
     * from here to olas_ui_init() must tolerate that: fall back to the
     * Parakeet model path so the strings below still resolve, and let the
     * notice already recorded explain things to the user. */
    const char *ops_name = ops ? ops->name : "(none)";
    const std::string model_path = beside_exe(
        o.model.empty() ? (std::strcmp(ops_name, "parakeet") == 0
                               ? OLAS2_DEF_MODEL : OLAS2_DEF_WHISPER)
                        : o.model);
    // A missing model must NOT stop the program.
    //
    // This used to print a message box and `return 1` here - before
    // olas_ui_init() is ever called - so double-clicking olas2.exe with no
    // model produced a dialog and then nothing. That reads as a crash, and it
    // hides everything the window can still tell you.
    //
    // Instead: remember the problem, keep going, and let the window open with
    // the reason in the pane (the same thing the Linux and macOS front ends
    // do). The worker then refuses to start because there is no model, but
    // the Options menu, the message pane and Clear all still work, so the
    // user can read what to do and go fetch it.
    char model_problem[1024] = {0};
    if (!file_exists(model_path)) {
        std::snprintf(model_problem, sizeof model_problem,
            "speech model not found: %s"
            "  \u2014 run fetch-models.ps1 (or pass --model PATH), "
            "then restart Olas2",
            model_path.c_str());
        std::fprintf(stderr, "olas2: %s\n", model_problem);
    }

    // The VAD model is optional: a missing file falls back to the energy gate
    // rather than refusing to start, which is how the Linux build behaves.
    g_vad_model = o.vad_model;
    if (g_vad_model.empty()) g_vad_model = beside_exe(OLAS2_DEF_VAD);

    g_device = o.device;

    // ---- verbose log ----
    if (g_verbose) {
        const std::string path = beside_exe(OLAS2_VERBOSE_LOG);
        g_verbose_log = std::fopen(path.c_str(), "w");
        if (g_verbose_log) {
            std::fprintf(g_verbose_log, "Olas2 verbose log\nengine: %s\nmodel:  %s\n\n",
                         ops_name, model_path.c_str());
            std::fflush(g_verbose_log);
        }
    }

    // ---- work context ----
    std::memset(&g_work, 0, sizeof g_work);
    g_work.ops = ops;
    g_work.ecfg.model_path = model_path.c_str();

    // ---- window ----
    char title[128];
    std::snprintf(title, sizeof title, "Olas2 \u2014 %s", ops_name);

    olas_ui_cfg ucfg;
    std::memset(&ucfg, 0, sizeof ucfg);
    ucfg.cfg         = &g_cfg;
    ucfg.cfg_path    = g_cfg_path.c_str();
    ucfg.on_source   = on_ui_source;
    ucfg.on_mode     = on_ui_mode;
    ucfg.on_save     = on_ui_save;
    ucfg.title       = title;
    ucfg.source_name = nullptr;   // the worker reports the real device once open
    // Empty when everything is fine; otherwise the reason, shown as the
    // window's first status line. The window always opens.
    //
    // Model problem wins over engine problem when both exist, because it is
    // the one the user can actually act on.
    const char *notice = model_problem[0]                                  ? model_problem
                       : !olas_ui_init_failure_notice.empty()               ? olas_ui_init_failure_notice.c_str()
                       : nullptr;
    ucfg.startup_notice = notice;

    if (!olas_ui_init(&ucfg)) {
        MessageBoxA(nullptr, "Could not create the main window.",
                    "OLAS", MB_OK | MB_ICONERROR);
        if (g_verbose_log) std::fclose(g_verbose_log);
        return 1;
    }

    // ---- worker ----
    // std::thread rather than the pipeline's own olas_thread, because the
    // pipeline's thread facilities are for its internal decode worker; this is
    // a higher-level lifetime, and using the C++ type keeps the join obvious.
    //
    // With no model there is nothing to start. The window is already up and
    // displaying why, so leave the thread unstarted rather than let it spin
    // against a missing file; join it conditionally below.
    std::thread worker;
    if (model_problem[0] == '\0' && olas_ui_init_failure_notice.empty() && ops)
        worker = std::thread(worker_main);

    // ---- update check ----
    if (!o.no_update_check && std::strcmp(OLAS2_UPDATE_REPO, "") != 0) {
        std::thread([] {
            std::this_thread::sleep_for(std::chrono::seconds(2));
            olas::UpdateInfo info = olas::check_for_updates(OLAS2_UPDATE_REPO, 5000);
            /* Three conditions, all required, before the user sees anything:
             * the request completed, a release is STRICTLY newer, and this
             * exact tag was not already dismissed. Checked here as well as in
             * check_for_updates() so the rule is impossible to bypass. */
            if (info.completed && info.outdated &&
                !olas_update_dismissed(info.tag_name.c_str())) {
                olas_ui_show_update_prompt(info.tag_name.c_str(),
                                           info.release_name.c_str(),
                                           olas::build_version(),
                                           info.html_url.c_str());
            }
        }).detach();
    }

    // ---- message loop ----
    olas_ui_run();

    // ---- shutdown ----
    g_quit.store(true);
    _InterlockedExchange((volatile long *)&g_stop, 1);
    if (worker.joinable()) worker.join();

    olas_ui_shutdown();

    if (g_verbose_log) {
        std::fclose(g_verbose_log);
        g_verbose_log = nullptr;
    }
    return 0;
}
