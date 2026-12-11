# Changelog

## 2.0.1

Build and stability release. Transcription behaviour is unchanged from 2.0.0.

**Windows now builds and launches.** 2.0.0 could not produce a working Windows
binary from the unified tree:

- `src/OLAS.rc` was referenced but never migrated, so `cmake` stopped at
  configure.
- The resource compiler was enabled only for non-MSVC — the toolchain that
  does not use it.
- The GUI died at load time with *"The ordinal NNN could not be located in the
  dynamic link library …olas2.exe"*. The window calls `TaskDialogIndirect`,
  which exists only in Common Controls v6, and a Win32 exe activates that only
  through a manifest. There was none. Now embedded.
- The MSVC runtime is linked statically and ggml's OpenMP is off, so the exe no
  longer needs the Visual C++ Redistributable.

**Fixed**

- Closing the window crashed after a device or mode switch — the worker freed
  its pipeline and the main thread freed it again. Shutdown is clean now.
- A missing model aborted before the window existed, which read as a crash. The
  window now opens and says why, on all three platforms.
- Voice detection had three different defaults across one codebase. It is now
  **off everywhere**, so a fresh install transcribes immediately with no model
  download for VAD. Turn it on in Options for better breaks on speech over music.
- `--diagnose` now names the active speech detector.
- Models reported as missing when the archive was unpacked from the wrong folder.
- Out-of-bounds read in the config parser, found with AddressSanitizer.
- The version string was hard-coded over the build's own, so every binary
  reported the same version regardless of what was built.

**Also**

- Linux and macOS now say `model loaded: …` as the first line, matching Windows.
- `# #` double prefix on Windows status messages.
- `docs/` holds one guide per platform; each release archive includes the one
  that applies to it.

---

## 2.0.0

**Parakeet TDT 0.6B v3 replaces Moonshine**, and OLAS becomes multiplatform —
Windows, Linux and macOS from one codebase.

- **One model, 25 European languages, auto-detected.** No per-language model
  switching. Lines are tagged `[spa]`, `[eng]` and so on in the same transcript.
- **~0.10–0.15 RTF on four cores** — a minute of audio in 6–9 seconds. CPU only:
  no GPU, no fan spin-up, flat memory.
- **Better numbers, punctuation and long words** than Moonshine, which is the
  main reason for the switch.
- **Whisper stays** as an automatic fallback for the 74 languages Parakeet does
  not cover. Nothing to configure.
- **Silero VAD** gates the model, so an idle room costs 0 % CPU. Onset pre-roll
  keeps the first phoneme, and the model receives whole utterances instead of
  fixed windows — fixed windows that start mid-word are what make chunked ASR
  hallucinate.
- **One pane, no Start/Stop.** The tool always listens; closing it stops it.
  Toolbar is Clear · Options.
- **Each platform captures its own way**: WASAPI loopback on Windows,
  `.monitor` on PipeWire/PulseAudio, BlackHole on macOS. System audio by
  default, microphone on request.
- **Spoken numbers become numerals** in English and Spanish.

Licence: MIT. Bundles whisper.cpp for the Parakeet runtime, ggml backends and
Silero VAD; model provenance is recorded here.
