# OLAS — Open Local Audio Scribe (Windows)

Real-time local speech-to-text for Windows. Two language panes side by side,
one model each, running entirely on your machine. No cloud, no telemetry, no
account, no API keys, no network at runtime.

Ships with **English and Spanish**, and any **two of the ten supported
languages** can be swapped in with a double-click — no rebuild, no editing
files. See [Changing the languages](#changing-the-languages).

Built for meetings, interviews, lectures and interpretation — the situations
where a transcript needs to keep up with people talking, and where the audio
should never leave the machine. Captures what the machine is *playing* via
WASAPI loopback, so it works on calls, videos and streams without a virtual
cable.

**Accuracy is the design goal.** Where a trade-off exists between staying
current and keeping every word, this program keeps the word.

> **Note on how this was built.** OLAS was heavily vibe-coded: roughly 95% of
> the code was written by different agentic AI models, with a human directing
> the design, testing on real hardware and deciding what shipped. The
> measurements in [PATCHNOTES.md](PATCHNOTES.md) exist because the AI-written
> parts got things confidently wrong more than once, and only measurement
> caught it. Treat the code accordingly: it works, but it has not had a
> conventional human review.

---

## What it does

- **Two languages at once** — any two of ten, each in its own pane with
  independent Start/Stop, collapse and decouple-to-window controls
- **Changing the languages** — a chooser with the full list; pick two and it
  downloads what is needed. English and Spanish ship in the box
- **Community models too** — for the three languages Moonshine has no
  streaming model for (Japanese, Korean, Ukrainian), the older
  Community-licensed non-streaming models are offered so they work at all
- **Choose the model per pane** — Options → **Pane 1 / Pane 2 model** lists the
  models you have downloaded
- **Single-model mode** — set a pane to **None** and the other takes the whole
  window
- **Each line says which model made it** — `[en-med]`, `[ar-small]`
- **Focus mode** — hides the toolbar and pane headers so the transcript fills
  the window
- **Live transcript file** — written line by line to `olas-moonshine-notes.txt`
- **Options popup** — capture device, model per pane, zoom, timestamps,
  light/dark theme, auto-scroll
- **Update check** — asks GitHub whether a newer release exists
- **Diagnostics** — `-v` writes per-line latency to `olas-debug.log`, `--stats`
  prints inference diagnostics on exit

## Modes

There is no mode setting. **The model you pick decides it**, so the two can no
longer contradict each other:

| you pick | mode | cores |
| -------- | ---- | ----- |
| one small model | Potato | 1 |
| two small models | Potato | 1 + 1 |
| one medium model | Normal | 3 |
| medium + small | Normal | 3 + 1 |
| two medium models | Normal | 2 + 2 |

Community models smaller than Small Streaming count as "small" for this.
On a machine with fewer cores than the table asks for, the total is capped
and every model still gets at least one core.

To change a model: **Options → Pane 1 / Pane 2 model**, then restart. Changing
which *languages* you have at all is the chooser's job (below).

## Changing the languages

OLAS transcribes **two languages at a time**. Out of the box it runs **English
and Spanish** — on first launch it asks whether you want *Normal* (more
accurate) or *Potato* (lighter on the CPU), and starts with the two panes.
Nothing has to be downloaded or configured for that.

To use two **different** languages:

1. Double-click **`ChangeLanguage.cmd`** (in the OLAS folder, next to `OLAS.bat`).
2. Pick a language in each of the two lists.
3. Press **Start** and wait for the download — once per language, a minute or
   two on a normal connection.
4. Start OLAS as usual (`OLAS.bat`).

That is all. The choice is remembered, the models keep working offline, and
running the chooser again at any time changes it.

**To go back to English and Spanish:** run `ChangeLanguage.cmd` again and pick
those same two from the lists. The models are already on disk, so it finishes
immediately with no download. (Or delete `olas-languages.txt` from the OLAS
folder — absent, OLAS falls back to English and Spanish.)

> The download happens **only when you pick a language you do not already
> have**. English and Spanish are already there from the installer.
>
> If a language seems to have no effect, check the `models\` folder contains
the folder the chooser named (for example `models\arabic-stream-tiny`). The
chooser writes its choice to `olas-languages.txt`, one line per language, and
OLAS reads that file at startup.

### Available languages

| Language | Models offered | Notes |
| -------- | -------------- | ----- |
| English | Medium, Small, Tiny | Medium is the most accurate |
| Spanish | Small, Tiny | |
| German | Small, Tiny | |
| Arabic | Tiny | |
| Mandarin | Tiny | |
| Tagalog | Tiny | |
| Vietnamese | Tiny | |
| Japanese | Community Base, Community Tiny | No streaming model exists |
| Korean | Community Tiny | No streaming model exists |
| Ukrainian | Community Base | No streaming model exists |

**Streaming** models are the current ones and keep up with live speech.
**Community** models are Moonshine's older non-streaming models, used only for
Japanese, Korean and Ukrainian, which have no streaming model. They are slower
to respond but work.

If you pick a language written in a non-Latin script (Arabic, Japanese,
Korean, Mandarin, Ukrainian) OLAS adjusts a decoder setting automatically;
there is nothing to configure.

## Download and run

1. Open the
   [Releases page](https://github.com/Igna-Mendez/Open-Local-Audio-Scribe-OLAS/releases).
2. Download the latest `OLAS-win64-1.6.x.zip`.
3. Extract it anywhere.
4. Double-click **`OLAS.bat`**.

The zip contains everything: the executable, the runtime DLL, and the three
models English and Spanish need. Nothing else to install. Other languages
are one extra download through `ChangeLanguage.cmd`.

**Requirements**

- Windows 10 21H2 or newer (Windows 11 recommended)
- x64 CPU with AVX2 — Intel Haswell (2013) or AMD Excavator (2015) and newer
- 4+ logical CPU threads recommended
- ~800 MB free disk
- **Microsoft Visual C++ Redistributable (x64)** — see below

No GPU is used or required.

### If OLAS does not start

The most common cause is the **Microsoft Visual C++ Redistributable** being
missing. OLAS and the Moonshine engine it runs on are built with Visual
Studio, so they need those runtime DLLs. Windows ships some of them but not
all, and a freshly installed Windows, or one that has never run a
Visual-Studio-built program, may not have the version OLAS needs.

**Symptom:** double-clicking `OLAS.bat` does nothing, or Windows shows
*"The code execution cannot proceed because VCRUNTIME140.dll was not found"*
or *"MSVCP140.dll was not found"*.

**Fix:** install the x64 Visual C++ Redistributable, then try again:

<https://aka.ms/vs/17/release/vc_redist.x64.exe>

That is a Microsoft download, about 25 MB. Install it once; every other
program that needs it benefits too. Nothing else about OLAS changes.

## How it works

```
WASAPI loopback (miniaudio)
        |  16 kHz mono s16, 50 ms chunks
        v
capture.c ring buffer
        |  capture_read_chunk()
        v
capture thread
        |  Engine::feed() -> AudioQueue per language (lossless, non-blocking)
        v
worker thread per language
        |  Moonshine Transcriber (streaming)
        v
listener -> Win32 RichEdit, and to olas-moonshine-notes.txt
```

Two models run in parallel, each processing the same audio stream. Both
transcribe everything; you read the pane for the language being spoken. This is
simpler and more robust than language detection, at the cost of the non-target
pane producing nonsense — a known limitation, discussed in
[PATCHNOTES.md](PATCHNOTES.md).

Each language runs on its own worker thread with its own Transcriber, on its
own CPU core set. The core budget and per-model split are derived from the
detected hardware at startup.

### Source layout

```
src/
    main_win.cpp         entry point, CLI, capture thread
    moonshine_engine.*   Engine, worker slots, Streaming/NonStreaming workers
    resource_plan.*      CPU detection, per-model core split, affinity
    model_catalog.*      which models are on disk, for the picker
    win32_ui.*           panes, toolbar overlay, buttons, popup menu
    capture.c / .h       WASAPI loopback + ring buffer
    miniaudio.h          vendored miniaudio 0.11
    update_check.*       GitHub release check
    transcript_sink.h    engine <-> UI abstraction
tools/
    languages.tsv                  the model catalog (name -> CDN path)
    ChangeLanguage.ps1             the language chooser (GUI)
    fetch-streaming-models.ps1     downloads models named in the catalog
cmake/
    copy-models.cmake    bundles models into the release zip
ChangeLanguage.cmd     double-click launcher for the chooser
```

## Configuration

`olas-win.conf` holds the transcription parameters:

```ini
[general]
vad_threshold = 0.5             # speech/silence threshold
vad_max_segment_duration = 12   # longest single line, seconds
transcription_interval = 1.0    # how often the decoder re-runs
```

Delete it and built-in defaults apply. Bad values and unknown keys warn on
stderr; they never stop the program starting.

Threading, affinity and the model choice are not configured here — they come
from the hardware probe and from `olas-languages.txt`, which records which
model each pane runs. Both the language chooser and **Options → Pane N model**
write that file, so the two cannot disagree.

## Command line

| Flag | Description | Default |
|---|---|---|
| `-l, --language CODE[,CODE]` | Language codes (see below) | from `olas-languages.txt`, else `en,es` |
| `-m, --model PATH[,PATH]` | Model directory per language | resolved from the arch |
| `-a, --arch N[,N]` | 0=Tiny, 1=Base, 2=TinyStreaming, 4=SmallStreaming, 5=MediumStreaming | from `olas-languages.txt` |
| `-q, --chunk-ms MS` | Capture chunk (20..1000) | `50` |
| `-v, --verbose` | Write `olas-debug.log` | off |
| `-c, --config PATH` | Transcription parameters file | `olas-win.conf` |
| `--no-update-check` | Skip the release check | off |
| `--stats` | Print inference diagnostics on exit | off |
| `-h, --help` | Show help | |

`3=BaseStreaming` is rejected — declared in Moonshine's C API for
forward-compatibility but not supported.

Supported language codes: `en es de ar zh vi tl ja ko uk`. Running without
`-l` uses the two languages chosen in the language chooser (kept in
`olas-languages.txt`), so the normal way to change languages is the chooser,
not the command line.

## Built with

- **[Moonshine Voice](https://github.com/moonshine-ai/moonshine)** — the
  speech-to-text models and C++ runtime. Streaming architectures, plus the
  Community-licensed non-streaming models for the languages that have no
  streaming checkpoint. Model list and licences: see
  [Changing the languages](#changing-the-languages).
- **Win32 / RichEdit** — the user interface, with a custom button class for
  theme-aware controls.
- **[miniaudio](https://github.com/mackron/miniaudio)** — WASAPI loopback
  capture, vendored single-header.
- **ONNX Runtime** — inference, built as part of Moonshine's CMake project.

## Building from source

Prerequisites: Visual Studio 2022 Build Tools with "Desktop development with
C++", CMake ≥ 3.20, Git, PowerShell 5.1+, and optionally Ninja.

```bat
git clone https://github.com/Igna-Mendez/Open-Local-Audio-Scribe-OLAS.git
cd Open-Local-Audio-Scribe-OLAS
powershell -ExecutionPolicy Bypass -File setup.ps1

mkdir build
cd build
cmake -G Ninja -DCMAKE_BUILD_TYPE=Release ..
cmake --build . --config Release -j
```

`setup.ps1` checks the toolchain, fetches the three release-default models
into `models\`, and prints the exact configure command.

To build a checkout that carries other languages, fetch them first — the
releaser bundles whatever is in `models\`:

```bat
powershell -ExecutionPolicy Bypass -File tools\fetch-streaming-models.ps1 -Language ar,de
powershell -ExecutionPolicy Bypass -File tools\fetch-streaming-models.ps1 -All
```

`-All` fetches the whole catalog (~1 GB). `tools\languages.tsv` is the list.

The first configure downloads the **Moonshine SDK** — a prebuilt release
archive (~26 MB) containing the headers, the import libraries and
`onnxruntime.dll`. Nothing is built from source, so configure takes a minute or
two rather than the 5–15 minutes a source build of ONNX Runtime would need.

It follows Moonshine's **latest** release, and stays current: the configure
records which release it fetched, checks for a newer one each time, and
re-downloads when there is one. Reconfigure to pick up a new release.

| option | effect |
| --- | --- |
| `-DMOONSHINE_VERSION=v0.1.5` | pin a specific release instead of latest |
| `-DMOONSHINE_REFRESH=1` | force a re-download now |
| `-DMOONSHINE_SDK_DIR=<dir>` | use an SDK already on disk |

Deleting `build\moonshine-sdk\` also forces a fresh download. Offline, or if
the release check fails, the cached SDK is kept rather than failing the
configure.

To produce a release zip, including the models:

```bat
cmake --build . --config Release --target zip -j
```

Creates `build\dist\OLAS-win64-<version>.zip`.

Cross-compiling from Linux with mingw-w64 is also supported via
`mingw-toolchain.cmake`.

## Reporting bugs

Open an issue at
<https://github.com/Igna-Mendez/Open-Local-Audio-Scribe-OLAS/issues> with your
Windows version and CPU model, the output of `olas_win.exe -l en,es -v --stats`,
which mode you are running, and what you expected versus what happened.

## License

MIT. Moonshine and miniaudio are both MIT; see `LICENSE` for the full text.
