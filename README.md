# OLAS — Open Local Audio Scribe

**Real-time, fully offline speech-to-text for Windows, Linux and macOS.**

OLAS transcribes **what your machine is playing** — a meeting, a video, a call —
in 25 European languages, locally. No account, no API key, no telemetry, no
network access at runtime.

| Platform | Audio source | Front end |
| --- | --- | --- |
| **Windows** 10/11 x64 | WASAPI loopback | Win32 |
| **Linux** | PipeWire / PulseAudio `.monitor` | GTK4 |
| **macOS** | BlackHole (or Loopback) | GTK4 |

All three ship a window and a terminal build from the same engine.

---

## Install

**Prebuilt binaries** — download the archive for your OS from
[Releases](https://github.com/Igna-Mendez/Open-Local-Audio-Scribe-OLAS/releases),
unpack it, and run the launcher. Models are bundled.

**From source**

| Platform | Build |
| --- | --- |
| Windows | `cd windows`<br>`cmake -B build -DOLAS2_FETCH_DEPS=ON`<br>`cmake --build build --config Release` |
| Linux | `cd linux && make whisper-deps && make` |
| macOS | `cd macos && ./setup-macos.sh` |

Platform guides: [Windows](docs/WINDOWS.md) · [Linux](docs/LINUX.md) · [macOS](docs/MACOS.md)

Then fetch the models once (~640 MB):

```bash
./tools/fetch-models.sh       # Linux / macOS
.\tools\fetch-models.ps1      # Windows
```

---

## What 2.0 changed

**Parakeet TDT 0.6B v3 replaces Moonshine**, and the three platforms are now one
codebase instead of three forks.

- **One model, 25 languages, auto-detected.** No per-language model switching.
  A Spanish line is tagged `[spa]`, an English one `[eng]`, in the same transcript.
- **~0.10–0.15 RTF on four cores** — a minute of audio in 6–9 seconds. CPU only:
  no GPU, no fan spin-up, flat memory.
- **Better numbers, punctuation and long words** than Moonshine, which is the main
  reason for the switch.
- **Whisper remains** as an automatic fallback for the 74 languages Parakeet does
  not cover. Nothing to configure; it takes over when needed.

See [CHANGELOG.md](CHANGELOG.md) for the full list.

---

## Usage

```bash
./olas2              # terminal
./olas2-gtk          # window          (Linux / macOS)
olas2.exe            # window          (Windows)
```

| Command | What it does |
| --- | --- |
| `--diagnose` | hardware probe, thread plan, effective settings |
| `--list-devices` | what can be captured |
| `--wav file.wav` | transcribe a file, no audio hardware needed |

| Device argument | Meaning |
| --- | --- |
| *(none)* / `auto` | system audio (default) |
| `auto:loop` | system audio, fail if unavailable |
| `auto:input` | microphone instead |
| `BlackHole 2ch` | a specific device by name |
| `file:path.wav` | a file |

---

## How it works

```
system audio ─► capture (20 ms) ─► ring ─► Silero VAD
                                               │
                                 speech segments (300 ms – 5 s)
                                               │
                                     Parakeet TDT 0.6B v3
                                               │
                     digits, punctuation, language tag, wrapping
                                               │
                                 terminal / window / file
```

---

## Layout

```
core/      portable: config, language table, ring, thread plan,
           sinks, text writer, hardware probe       ┐ ONE copy,
engine/    portable: engine interface, Parakeet,    │ compiled by
           Whisper, Silero VAD, pipeline            ┘ every platform
tests/     shared model-free suite

macos/     Core Audio capture (Objective-C), GTK front end, Makefile
linux/     PulseAudio capture, GTK front end, Makefile
windows/   WASAPI capture, Win32 front end, CMakeLists.txt

tools/     fetch-models, whisper.cpp (cloned at build time)
```

`core/` and `engine/` are the single source of truth for transcription behaviour.
Each platform directory holds only its audio capture and its window, so building
one OS never needs the other two.

---

## Languages

**Parakeet (default) — 25, auto-detected, one model:**

Bulgarian, Croatian, Czech, Danish, Dutch, English, Estonian, Finnish, French,
German, Greek, Hungarian, Italian, Latvian, Lithuanian, Maltese, Polish,
Portuguese, Romanian, Russian, Slovak, Slovenian, Spanish, Swedish, Ukrainian.

**Whisper (fallback) — 99 languages**, used automatically for anything outside
that set.

Filter output with `lang_filter = es,en` in `olas2.conf`; empty means everything.

---

## Configuration

`olas2.conf` controls VAD, timestamps, fonts, language filter and thread mode.
Every key is optional; delete the file to restore defaults. `olas2 --diagnose`
prints what is actually in effect and where each value came from.

Voice-activity detection (Silero) is **off by default**: the energy gate needs no
model file and gives continuous output, which is what a fresh install should do.
Turn it on in Options, or with `vad_enabled = yes`; it improves line breaks on
speech over music. Restart required.

---

## License

MIT — see [LICENSE](LICENSE). Bundles
[whisper.cpp](https://github.com/ggml-org/whisper.cpp) (MIT) for the Parakeet
runtime, ggml backends and Silero VAD. Model provenance is in
[CHANGELOG.md](CHANGELOG.md).
