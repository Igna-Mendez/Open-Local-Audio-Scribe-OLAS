// main_win.cpp — OLAS for Windows: entry point, CLI, wiring.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#include <avrt.h>
#include "update_check.h"
#include "model_catalog.h"

#include "moonshine_engine.h"
#include "transcript_sink.h"
#include "win32_ui.h"

extern "C" {
#include "capture.h"
}

using namespace olas;

// ---------------- config ----------------

static std::vector<LanguageConfig> g_configs;
static double g_silence_rms        = DEF_SILENCE_RMS;
static int    g_capture_chunk_ms   = DEFAULT_CAPTURE_CHUNK_MS;
static bool   g_no_update_check    = false;
static bool   g_show_stats         = false;

static FILE *g_notes   = nullptr;
static std::atomic<bool> g_running{true};

// Chosen on first run, or read from the saved file. Unset means the user has
// not been asked yet and the CLI did not specify an arch.

// ---------------- Win32 transcript sink ----------------

class Win32Sink : public TranscriptSink {
public:
    void post(TranscriptEvent ev) override {
        win32_ui_post_update(ev.slot,
                             ev.prefix.c_str(),
                             ev.body.c_str(),
                             ev.is_final ? 1 : 0,
                             ev.is_error ? 1 : 0);
    }
};

// ---------------- capture thread ----------------

struct CaptureArgs {
    Engine *engine = nullptr;
    int     chunk_samples = 0;
};

static void capture_loop(CaptureArgs *a) {
    // The capture thread must not be confined to the inference cores. Those
    // are deliberately narrow (a few CPUs); sharing them would let the decoder
    // starve the audio feed, which shows up as stutter and lag rather than as
    // dropped audio. Lift any inherited restriction and widen to the whole
    // machine.
    DWORD_PTR process_mask = 0, system_mask = 0;
    if (GetProcessAffinityMask(GetCurrentProcess(), &process_mask, &system_mask))
        SetThreadAffinityMask(GetCurrentThread(), process_mask);

    // Register with the Multimedia Class Scheduler Service. MMCSS gives the
    // audio thread a guaranteed slice and ducking priority over normal work,
    // which is enough to keep the capture path glitch-free without needing
    // TIME_CRITICAL (which can starve the rest of the system).
    DWORD mmcss_index = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Audio", &mmcss_index);
    if (!mmcss) {
        win32_ui_post_status("warning: MMCSS registration failed; audio may glitch under load");
    }

    std::vector<int16_t> pcm((size_t)a->chunk_samples);
    while (g_running.load()) {
        if (!capture_read_chunk(pcm.data())) {
            if (!g_running.load()) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }
        a->engine->feed(std::make_shared<const std::vector<int16_t>>(pcm));
    }

    if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
}

// ---------------- CLI helpers ----------------

static std::vector<std::string> argv_to_utf8(int &argc_out) {
    int argc = 0;
    LPWSTR *wargv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::vector<std::string> out;
    if (!wargv) { argc_out = 0; return out; }
    out.reserve((size_t)argc);
    for (int i = 0; i < argc; ++i) {
        int n = WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, nullptr, 0, nullptr, nullptr);
        std::string s((size_t)(n > 0 ? n - 1 : 0), '\0');
        if (n > 0)
            WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, &s[0], n, nullptr, nullptr);
        out.push_back(std::move(s));
    }
    LocalFree(wargv);
    argc_out = argc;
    return out;
}

// Default model folder for (language, architecture), used when the user has
// not chosen languages with the chooser and did not pass -m.
//
// These names MUST match the folder column of tools\languages.tsv, which is
// what the chooser downloads and what setup.ps1 / the dist target bundle. The
// first cut of the multi-language work left this returning the old
// small-streaming-<lang> style while the catalog had moved to
// <language>-stream-<size>, so a default install looked for
// models\small-streaming-es when the zip contained models\spanish-stream-small
// and nothing loaded. Verified against the catalog by tests/dir_check.
//
// The language names are spelled out rather than derived, because the catalog
// is not regular: English has medium/small/tiny, Spanish small/tiny, and the
// community languages (ja, ko, uk) have base/tiny with no streaming model.
static const char *lang_base_name(const std::string &lang) {
    if (lang == "en") return "english";
    if (lang == "es") return "spanish";
    if (lang == "de") return "german";
    if (lang == "ar") return "arabic";
    if (lang == "zh") return "mandarin";
    if (lang == "tl") return "tagalog";
    if (lang == "vi") return "vietnamese";
    if (lang == "ja") return "japanese";
    if (lang == "ko") return "korean";
    if (lang == "uk") return "ukrainian";
    return nullptr;
}

static std::string default_model_dir(int arch, const std::string &lang) {
    const char *base = lang_base_name(lang);
    if (!base) return "models\\" + lang;   // unknown: let the loader report it

    // Community (non-streaming) architectures are Tiny/Base and are named
    // <language>-community-<size>. Streaming ones are <language>-stream-<size>.
    switch (arch) {
        case ARCH_TINY_STREAMING:
            return "models\\" + std::string(base) + "-stream-tiny";
        case ARCH_SMALL_STREAMING:
            return "models\\" + std::string(base) + "-stream-small";
        case ARCH_MEDIUM_STREAMING:
            return "models\\" + std::string(base) + "-stream-medium";
        case ARCH_TINY:
            return "models\\" + std::string(base) + "-community-tiny";
        default:
            return "models\\" + std::string(base) + "-community-base";
    }
}

// ---------------------------------------------------------------------------
// Language selection written by tools\ChangeLanguage.ps1
// ---------------------------------------------------------------------------
//
// The chooser writes one line per language to olas-languages.txt beside the
// executable:
//
//     <code>|<model folder>|<arch>|<nonlatin>
//
// e.g.  en|english-stream-medium|5|0
//       ar|arabic-stream-tiny|2|1
//
// The model folder is a name from tools/languages.tsv, so it is the folder
// under models\ that the chooser downloaded -- NOT the old
// small-streaming-<lang> scheme. That is the whole point of the file: it
// lets the model layout and the architecture be chosen per language at run
// time, instead of being derived from the code alone.
//
// An explicit -l on the command line overrides this file, and a missing or
// malformed file falls back to the built-in English + Spanish default. A
// user who never runs the chooser sees no change at all.
struct LanguagePick {
    std::string code;
    std::string model_dir;
    int arch = 0;
    bool non_latin = false;
};

static std::string exe_dir() {
    char buf[MAX_PATH] = {0};
    DWORD n = GetModuleFileNameA(nullptr, buf, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return ".";
    std::string p(buf, n);
    const size_t slash = p.find_last_of("\\/");
    return (slash == std::string::npos) ? std::string(".") : p.substr(0, slash);
}

// Turn "models\foo" into "<dir of the exe>\models\foo".
//
// Every file OLAS looks for lives beside the executable -- the models, the
// language choice, the notes file, the log. Resolving them against the
// *working directory* instead is what made running olas_win.exe directly
// from build\ fail with "Failed to initialise Moonshine": the models were
// looked for in build\models instead of the folder that actually has them.
// OLAS.bat hides this because it does `cd /d "%~dp0"` before starting the
// exe, so the working directory happened to be right.
//
// Absolute paths are returned, not relative ones, so nothing downstream can
// reintroduce a dependency on where the process was started from.
static std::string beside_exe(const std::string &rel) {
    if (rel.empty()) return rel;
    // Already absolute (a drive letter or a UNC path): leave it alone, so an
    // explicit -m still wins.
    if (rel.size() >= 2 && rel[1] == ':') return rel;
    if (rel.size() >= 2 && (rel[0] == '\\' || rel[0] == '/')) return rel;
    return exe_dir() + "\\" + rel;
}

static bool parse_int_str(const std::string &s, int &out) {
    if (s.empty()) return false;
    char *end = nullptr;
    const long v = std::strtol(s.c_str(), &end, 10);
    if (end == s.c_str() || *end != '\0') return false;
    out = (int)v;
    return true;
}

// Where olas-languages.txt is looked for, in order.
//
// The chooser (tools\ChangeLanguage.ps1) writes this file, and both it and
// this app have to agree on where that is, or a language change silently
// does nothing and OLAS falls back to the built-in English + Spanish.
// That is exactly what happened: the chooser wrote to the repo root while
// the app read beside the exe, so a normal `cmake --build` tree (exe in
// build\, file written one level up) never saw the choice at all.
//
// Rather than pin one location and require every build layout to match, the
// app looks in the places the file can legitimately be:
//
//   1. beside the executable  -- the release layout, and what the chooser
//      uses when it runs next to the exe
//   2. one directory up       -- a cmake build tree, where the exe is in
//      build\ and the chooser (run from the repo root) writes to the root
//
// The first hit wins, so a release install can never be affected by a stray
// file in a parent directory.
static std::vector<std::string> language_choice_paths() {
    const std::string exe = exe_dir();
    std::vector<std::string> paths;
    paths.push_back(exe + "\\olas-languages.txt");

    // Parent of the exe dir. Only meaningful when there is a separator to
    // drop; a relative "." gets no parent entry.
    const size_t slash = exe.find_last_of("\\/");
    if (slash != std::string::npos && slash > 0) {
        const std::string parent = exe.substr(0, slash);
        // Avoid a duplicate when exe_dir() collapsed to something odd.
        if (parent != exe)
            paths.push_back(parent + "\\olas-languages.txt");
    }
    return paths;
}

static std::vector<LanguagePick> load_language_choices() {
    std::vector<LanguagePick> out;

    FILE *f = nullptr;
    std::string path;
    for (const auto &candidate : language_choice_paths()) {
        f = std::fopen(candidate.c_str(), "r");
        if (f) { path = candidate; break; }
    }
    if (!f) return out;

    std::fprintf(stderr, "languages: reading %s\n", path.c_str());

    char line[512];
    while (std::fgets(line, sizeof line, f)) {
        std::string s(line);
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r' ||
                              s.back() == ' ' || s.back() == '\t'))
            s.pop_back();
        if (s.empty() || s[0] == '#') continue;

        // split on '|'
        std::vector<std::string> f4;
        size_t start = 0;
        for (size_t i = 0; i <= s.size(); ++i) {
            if (i == s.size() || s[i] == '|') {
                f4.push_back(s.substr(start, i - start));
                start = i + 1;
            }
        }
        if (f4.size() < 3) {
            std::fprintf(stderr,
                         "olas-languages.txt: ignoring malformed line: %s\n",
                         s.c_str());
            continue;
        }

        LanguagePick p;
        p.code      = f4[0];
        // The chooser writes a folder name from tools/languages.tsv. Resolve
        // it beside the exe, the same as the default path, so the two agree
        // about where models live.
        p.model_dir = beside_exe("models\\" + f4[1]);
        if (!parse_int_str(f4[2], p.arch)) {
            std::fprintf(stderr,
                         "olas-languages.txt: bad arch '%s' for %s; skipping\n",
                         f4[2].c_str(), p.code.c_str());
            continue;
        }
        p.non_latin = (f4.size() >= 4 && f4[3] == "1");
        out.push_back(std::move(p));
    }
    std::fclose(f);

    // The app runs at most two languages side by side.
    if (out.size() > 2) out.resize(2);
    return out;
}

static void usage(const char *prog) {
    std::fprintf(stderr,
                 "olas_win - Open Local Audio Scribe for Windows\n\n"
                 "Usage: %s [options]\n\n"
                 "  -m, --model PATH[,PATH]    Model directory per language\n"
                 "  -a, --arch N[,N]           Architecture per language [4=SmallStreaming]\n"
                 "  -l, --language CODE[,CODE] Comma-separated language codes [en,es]\n"
                 "  -r, --rms THRESHOLD        Silence RMS threshold [%.0f]\n"
                 "  -q, --chunk-ms MS          Capture chunk in ms [%d]\n"
                 "  -v, --verbose              Verbose logging to %s\n"
                 "  -c, --config PATH          Transcription parameters [olas-win.conf]\n"
                 "  --spelling LANG[,LANG]     Enable spelling mode for listed languages\n"
                 "  --stats                    Print inference diagnostics on exit\n"
                 "  -h, --help                 Show this help\n\n"
                 "Architecture numbers:\n"
                 "  0=Tiny  1=Base  2=TinyStreaming  4=SmallStreaming  5=MediumStreaming\n"
                 "  (3=BaseStreaming is not supported by Moonshine and is rejected.)\n\n"
                 "Keyterms: put one term per line in contexts/active-<lang>.txt.\n"
                 "Moonshine docs warn that lists over 20 terms cause phantom words.\n",
                 prog, DEF_SILENCE_RMS, DEFAULT_CAPTURE_CHUNK_MS, VERBOSE_LOG_FILE);
}

// ---------------- UI callbacks ----------------

static Engine *g_engine = nullptr;

static void on_toggle(int slot) {
    if (!g_engine) return;
    g_engine->toggle(slot);
    win32_ui_set_pane_enabled(slot, g_engine->is_enabled(slot) ? 1 : 0);
}

static void on_device(int device_index) {
    // Restart capture on the new device. Audio is dropped briefly.
    capture_stop();
    capture_start(device_index);
}

// ---------------- main ----------------

int main() {
    if (!std::getenv("MOONSHINE_ORT_SINGLE_THREAD"))
        _putenv_s("MOONSHINE_ORT_SINGLE_THREAD", "1");

    int argc = 0;
    std::vector<std::string> argv = argv_to_utf8(argc);

    std::vector<std::string> languages, models, spelling_langs;
    std::vector<int>         arches;
    // Resolve the default config beside the exe, like everything else.
    // default_path() returns a bare "olas-win.conf", which would otherwise be
    // looked up relative to the working directory and silently not found when
    // the exe is started from somewhere other than its own folder (from
    // build\, or from a shortcut with a different start-in directory).
    // $OLAS_CONFIG, if set, is taken exactly as given.
    std::string config_path = OlasConfig::default_path();
    if (!std::getenv("OLAS_CONFIG"))
        config_path = beside_exe(config_path);

    for (int i = 1; i < argc; ++i) {
        const std::string &a = argv[i];
        auto need = [&](const char *name) -> bool {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "%s requires an argument\n", name);
                return false;
            }
            return true;
        };
        if (a == "-m" || a == "--model") {
            if (!need("--model")) return 1;
            models = split_csv(argv[++i]);
        } else if (a == "-l" || a == "--language") {
            if (!need("--language")) return 1;
            languages = split_csv(argv[++i]);
        } else if (a == "-a" || a == "--arch") {
            if (!need("--arch")) return 1;
            arches.clear();
            for (auto &tok : split_csv(argv[++i])) {
                int v;
                if (!parse_int(tok.c_str(), v) || !valid_arch(v)) {
                    std::fprintf(stderr, "invalid --arch: %s\n", tok.c_str());
                    return 1;
                }
                arches.push_back(v);
            }
        } else if (a == "-v" || a == "--verbose") {
            g_verbose = true;
        } else if (a == "-r" || a == "--rms") {
            if (!need("--rms")) return 1;
            double v;
            if (!parse_double(argv[++i].c_str(), v) || v < 0.0) {
                std::fprintf(stderr, "invalid --rms\n"); return 1;
            }
            g_silence_rms = v;
        } else if (a == "-q" || a == "--chunk-ms") {
            if (!need("--chunk-ms")) return 1;
            int v;
            if (!parse_int(argv[++i].c_str(), v) || v < 20 || v > 1000) {
                std::fprintf(stderr, "invalid --chunk-ms\n"); return 1;
            }
            g_capture_chunk_ms = v;
        } else if (a == "--no-update-check") {
            g_no_update_check = true;
        } else if (a == "--spelling") {
            if (!need("--spelling")) return 1;
            spelling_langs = split_csv(argv[++i]);
        } else if (a == "-c" || a == "--config") {
            if (!need("--config")) return 1;
            config_path = argv[++i];
        } else if (a == "--stats") {
            g_show_stats = true;
        } else if (a == "-h" || a == "--help") {
            usage(argv[0].c_str()); return 0;
        } else {
            std::fprintf(stderr, "unknown option: %s\n", a.c_str());
            usage(argv[0].c_str()); return 1;
        }
    }

    // Language/model selection, in priority order:
    //   1. -l on the command line (and -m / -a if given)
    //   2. olas-languages.txt, written by the language chooser
    //   3. the built-in English + Spanish default
    //
    // The chooser's file also carries the model folder and architecture, so
    // when it is used those must not be re-derived from arch defaults below.
    // A -l on the command line wins over the saved choice, by design. Say so:
    // the file may name a different model, and without this it looks like the
    // saved choice was ignored rather than overridden. This is what made
    // OLAS.bat's old "-l en,es" so confusing -- the picker saved correctly and
    // the app loaded English and Spanish every time anyway.
    std::vector<LanguagePick> picks;
    const bool from_file = languages.empty();
    if (!from_file) {
        std::fprintf(stderr,
                     "languages: -l on the command line wins over "
                     "olas-languages.txt, which is therefore ignored\n");
    }
    if (from_file) {
        picks = load_language_choices();
        if (!picks.empty()) {
            for (const auto &p : picks) {
                languages.push_back(p.code);
                models.push_back(p.model_dir);
                arches.push_back(p.arch);
            }
            std::fprintf(stderr, "languages from olas-languages.txt:\n");
            for (const auto &p : picks)
                std::fprintf(stderr, "  %s  %s  arch=%d%s\n",
                             p.code.c_str(), p.model_dir.c_str(), p.arch,
                             p.non_latin ? " (non-latin)" : "");
        }
    }

    // A choice file that exists but names no model is a hard error, not a
    // fall-back: the user explicitly asked for nothing, and quietly starting
    // English + Spanish instead would hide the mistake. A MISSING file is
    // different - that is a first run, and gets the default.
    if (from_file && !picks.empty() && languages.empty()) {
        MessageBoxW(nullptr,
            L"No model is selected.\n\n"
            L"Open Options and choose a model for at least one pane, or run "
            L"ChangeLanguage.cmd to pick languages.",
            L"OLAS", MB_OK | MB_ICONERROR);
        return 1;
    }

    if (languages.empty()) { languages.push_back("en"); languages.push_back("es"); }

    for (const auto &l : languages) {
        if (!is_supported_language(l)) {
            std::fprintf(stderr, "unsupported language: %s\n", l.c_str());
            std::fprintf(stderr,
                         "supported: en es de ar zh vi tl ja ko uk\n");
            return 1;
        }
    }
    // One or two: one is single-model mode, which is a supported layout (the
    // lone pane takes the full window). More than two is not.
    if (languages.size() > 2) {
        std::fprintf(stderr, "olas_win supports at most two languages\n");
        return 1;
    }

    // Model per pane.
    //
    // There is no longer an "English model" prompt, and no Normal/Potato
    // question: the model IS the choice, and the mode follows from it. The
    // two used to be independent settings that could contradict each other
    // ("Potato" with a Medium model loaded). See the core rules in
    // resource_plan.cpp.
    //
    // Priority, unchanged:
    //   1. -a on the command line, if given
    //   2. olas-languages.txt, written by the chooser or by Options
    //   3. the built-in default: Medium English + Small Spanish
    if (arches.empty()) {
        for (size_t i = 0; i < languages.size(); ++i) {
            // English has a Medium model and is the one language where the
            // default is the heavier one; everything else ships Small.
            arches.push_back(languages[i] == "en" ? ARCH_MEDIUM_STREAMING
                                                   : ARCH_SMALL_STREAMING);
        }
    } else if (arches.size() == 1 && languages.size() > 1)
        arches.assign(languages.size(), arches.front());
    else if (arches.size() != languages.size()) {
        std::fprintf(stderr, "--arch count mismatch\n"); return 1;
    }

    if (models.empty()) {
        models.reserve(languages.size());
        for (size_t i = 0; i < languages.size(); ++i)
            models.push_back(beside_exe(default_model_dir(arches[i],
                                                          languages[i])));
    } else if (models.size() == 1 && languages.size() > 1) {
        models.assign(languages.size(), models.front());
    } else if (models.size() != languages.size()) {
        std::fprintf(stderr, "--model count mismatch\n"); return 1;
    }

    for (size_t i = 0; i < languages.size(); ++i) {
        LanguageConfig c;
        c.language   = languages[i];
        c.model_path = models[i];
        c.arch       = arches[i];
        c.spelling   = std::find(spelling_langs.begin(), spelling_langs.end(),
                                 languages[i]) != spelling_langs.end();
        c.build_tag();     // "en-med", "ar-small", ...
        std::fprintf(stderr, "language %zu: %s  model=%s  arch=%d\n",
                     i, c.tag.c_str(), c.model_path.c_str(), c.arch);
        g_configs.push_back(std::move(c));
    }

    {
        std::vector<std::string> warnings;
        g_ocfg = OlasConfig::load(config_path, warnings);
        for (const auto &w : warnings)
            std::fprintf(stderr, "config: %s\n", w.c_str());
        std::fprintf(stderr,
            "config: %s  vad=%.2f max_seg=%ds interval=%.2fs\n",
            config_path.c_str(), g_ocfg.vad_threshold,
            g_ocfg.vad_max_segment_duration,
            g_ocfg.transcription_interval);
    }

    // Notes file: next to the exe (matches Linux behaviour).
    std::string notes_path = exe_dir() + "\\" + NOTES_FILE;
    g_notes = std::fopen(notes_path.c_str(), "w");
    if (!g_notes) {
        MessageBoxW(nullptr, L"Could not create the notes file.",
                    L"OLAS", MB_OK | MB_ICONERROR);
        return 1;
    }

    if (g_verbose) {
        const std::string verbose_path = beside_exe(VERBOSE_LOG_FILE);
        g_verbose_log = std::fopen(verbose_path.c_str(), "w");
        if (g_verbose_log) {
            std::fprintf(g_verbose_log, "OLAS verbose log\nlanguages:");
            for (auto &l : languages) std::fprintf(g_verbose_log, " %s", l.c_str());
            std::fprintf(g_verbose_log, "\narches:");
            for (auto &a : arches) std::fprintf(g_verbose_log, " %d", a);
            std::fprintf(g_verbose_log, "\nmodels:");
            for (auto &m : models) std::fprintf(g_verbose_log, " %s", m.c_str());
            std::fprintf(g_verbose_log, "\nspelling:");
            for (auto &l : languages) {
                const bool on = std::find(spelling_langs.begin(),
                                          spelling_langs.end(), l) != spelling_langs.end();
                std::fprintf(g_verbose_log, " %s=%s", l.c_str(), on ? "on" : "off");
            }
            std::fprintf(g_verbose_log, "\n\n");
            std::fflush(g_verbose_log);
        }
    }

    // Init capture (miniaudio / WASAPI).
    if (!capture_init()) {
        MessageBoxW(nullptr,
            L"Could not initialize audio (miniaudio / WASAPI).",
            L"OLAS", MB_OK | MB_ICONERROR);
        close_verbose_log();
        std::fclose(g_notes); return 1;
    }
    capture_set_chunk_samples(SAMPLE_RATE * g_capture_chunk_ms / 1000);

    // UI (owns the sink).
    Win32Sink sink;
    // Pane headers show the model tag ("en-med"), so build the list from the
    // configs rather than the bare language codes.
    std::vector<std::string> ui_tags;
    ui_tags.reserve(g_configs.size());
    for (const auto &c : g_configs) ui_tags.push_back(c.display_tag());

    if (!win32_ui_init(languages, ui_tags)) {
        MessageBoxW(nullptr, L"Could not create the main window.",
                    L"OLAS", MB_OK | MB_ICONERROR);
        capture_uninit();
        close_verbose_log();
        std::fclose(g_notes); return 1;
    }

    // Tell the UI which model each pane is running, so Options > Pane N model
    // ticks the right entry. Taken from the configs, not from the request, so
    // it reflects what was actually loaded.
    {
        std::vector<std::string> running;
        running.reserve(g_configs.size());
        for (const auto &c : g_configs) running.push_back(c.model_path);
        win32_ui_set_current_models(running);
    }
    win32_ui_populate_devices(0);

    // Engine.
    auto session_start = std::chrono::system_clock::now();
    Engine engine(g_configs, &sink, g_notes, g_silence_rms, session_start);
    g_engine = &engine;

    try {
        engine.start();
    } catch (const std::exception &e) {
        char msg[512];
        std::snprintf(msg, sizeof msg, "Failed to initialise Moonshine: %s", e.what());
        MessageBoxA(nullptr, msg, "OLAS", MB_OK | MB_ICONERROR);
        win32_ui_shutdown();
        capture_uninit();
        close_verbose_log();
        std::fclose(g_notes); return 1;
    }

    // Start capture.
    capture_start(0);

    // Capture thread.
    CaptureArgs cargs;
    cargs.engine = &engine;
    cargs.chunk_samples = SAMPLE_RATE * g_capture_chunk_ms / 1000;
    std::thread cap_thread(capture_loop, &cargs);

    if (!g_no_update_check && std::strcmp(OLAS_UPDATE_REPO, "") != 0) {
        std::thread([]{
            std::this_thread::sleep_for(std::chrono::seconds(2));
            olas::UpdateInfo info = olas::check_for_updates(OLAS_UPDATE_REPO, 5000);
            if (info.completed && info.outdated) {
                win32_ui_show_update_prompt(
                    info.tag_name.c_str(), info.release_name.c_str(),
                    olas::build_version(), info.html_url.c_str());
            }
        }).detach();
    }

    // Message loop (blocks until the main window closes).
    win32_ui_run(on_toggle, on_device);

    // Shutdown.
    g_running.store(false);
    capture_stop();
    if (cap_thread.joinable()) cap_thread.join();

    // Read the counters before stopping: stop() clears the slots, so
    // get_stats() would return zeros afterwards.
    std::vector<Engine::Stats> stats;
    if (g_show_stats) {
        for (size_t i = 0; i < languages.size() && i < engine.size(); ++i)
            stats.push_back(engine.get_stats((int)i));
    }

    engine.stop();
    g_engine = nullptr;

    win32_ui_shutdown();
    capture_uninit();

    if (g_show_stats) {
        for (size_t i = 0; i < languages.size() && i < stats.size(); ++i) {
            const auto st = stats[i];
            std::fprintf(stderr, "\n=== Slot %zu (%s) ===\n", i, languages[i].c_str());
            std::fprintf(stderr, "  chunks_pushed      : %llu\n",
                         (unsigned long long)st.chunks_pushed);
            std::fprintf(stderr, "  chunks_processed   : %llu\n",
                         (unsigned long long)st.chunks_processed);
            std::fprintf(stderr, "  queue_depth        : %llu\n",
                         (unsigned long long)st.queue_depth);
            std::fprintf(stderr, "  queue_max_depth    : %llu\n",
                         (unsigned long long)st.queue_max_depth);
            std::fprintf(stderr, "  inference_rtf      : %.3f\n", st.inference_rtf);
        }
    }

    // Under the log's mutex: the detached update-check thread may still be
    // writing to it. See close_verbose_log().
    close_verbose_log();
    if (g_notes) { std::fclose(g_notes); g_notes = nullptr; }

    return 0;
}
