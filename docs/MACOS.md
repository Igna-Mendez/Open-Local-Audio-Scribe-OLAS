# Building and testing OLAS on macOS

For **installing** a release, see [README-MACOS.md](../README-MACOS.md) — it
covers BlackHole, audio routing, volume and the window issue. This page is for
working on the source.

---

## Build

```bash
cd macos
./setup-macos.sh
```

Six steps: checks Homebrew, Xcode command line tools and Apple clang, builds the
vendored whisper.cpp (Parakeet + ggml + Silero VAD), builds OLAS, then downloads
the model (~640 MB). Prints `DONE` when finished.

**Apple clang only.** Do not use Homebrew GCC — its Objective-C frontend rejects
blocks, `@autoreleasepool` and `__bridge`, and the Metal backend will not
compile. The script checks this and fails early rather than two minutes into the
whisper.cpp build.

If it fails on `stdio.h`, the command line tools are half-installed:

```bash
sudo xcode-select --reset
sudo xcodebuild -license accept
```

### Everyday rebuilds

```bash
cd macos
make              # CLI + window
make no-gtk       # CLI only
make whisper-deps # re-fetch and rebuild whisper.cpp
```

---

## Test

Four levels, cheapest first. None need BlackHole or a sound card.

### 1. Unit tests (seconds)

```bash
cd macos
make test
```

Expect `180 checks, 0 failure(s)`. The same suite runs on Linux and Windows; a
failure here is a real regression, not a platform quirk.

Under a sanitizer:

```bash
make clean
make CFLAGS_C="-O1 -g -fsanitize=address,undefined -std=gnu11 -pthread" test
make clean
```

The test rule compiles and links in one command and has no separate `LDFLAGS`
hook, so the flags go through `CFLAGS_C`.

### 2. Transcribe a file (seconds, needs the model)

```bash
./olas2 --wav ../tools/whisper.cpp/samples/jfk.wav
```

Expect a header naming the model, then three or four `[eng]` lines beginning
`And so, my fellow Americans.`

Then the same file on the energy gate, which is the shipped default:

```bash
./olas2 --wav ../tools/whisper.cpp/samples/jfk.wav --vad-model -
```

Both must produce text. If only one does, the fault is in the VAD path.

### 3. Diagnostics

```bash
./olas2 --diagnose
```

```
  ggml devices    : 2           <- CPU plus Metal
  speech detector : energy gate (vad_enabled = no; no pause detection)
```

Two `ggml devices` means the Metal backend registered; `1` means CPU fallback.
`--diagnose` does not load the model, so it cannot report whether the GGUF is
present — that comes from a normal run.

### 4. The window

```bash
./olas2-gtk
```

With no model present it must open and show the reason as its first line rather
than exiting.

---

## Layout

```
macos/
  src/platform/capture_mac.m       Core Audio via miniaudio (Objective-C)
  src/platform/miniaudio_impl.m    the single MINIAUDIO_IMPLEMENTATION unit
  src/app/update_http_mac.m        NSURLSession update check
  src/app/main_gtk.c               front end wiring
  src/ui/ui_gtk.c                  GTK4 window
  Makefile                         two-stage build (see below)
```

`core/` and `engine/` at the repository root are shared with Linux and Windows.
Nothing platform-specific may go there.

### Why the build is two stages

The audio files include Core Audio headers that declare Objective-C **blocks**,
which neither gcc nor g++ can parse. They must be compiled as Objective-C.

whisper.cpp and ggml are C++ and link `libc++`, not `libstdc++`. The Makefile
invokes clang through `xcrun` — `/Library/Developer/CommandLineTools/usr/bin/clang`
is a legacy driver shim with no SDK sysroot, so running it directly fails even on
`#include <stdio.h>`.

---

## Troubleshooting

| Symptom | Fix |
| --- | --- |
| `stdio.h` not found | `sudo xcode-select --reset && sudo xcodebuild -license accept` |
| `unknown type name 'u_int'` | A POSIX feature macro leaked; the Makefile uses `-std=gnu11` for this reason |
| `Undefined symbols: _ggml_backend_metal_reg` | whisper.cpp was built without `-DGGML_METAL=ON`; re-run `./setup-macos.sh` |
| `Undefined symbols: std::__1::…` | `-lc++` missing from the link line |
| `libwhisper.a missing` | `./setup-macos.sh` or `make whisper-deps` |
| `speech model not found` | `../tools/fetch-models.sh` |
| `Gtk-WARNING` / `gdk_surface_thaw_updates` | GTK4-on-macOS noise, harmless |

---

## What to send if something fails

```bash
cd macos
./olas2 --diagnose > diag.txt 2>&1
./olas2 --wav ../tools/whisper.cpp/samples/jfk.wav --verbose >> diag.txt 2>&1
make test >> diag.txt 2>&1; echo "exit=$?" >> diag.txt
sw_vers >> diag.txt; uname -m >> diag.txt; clang --version >> diag.txt
pkg-config --modversion gtk4 >> diag.txt
```
