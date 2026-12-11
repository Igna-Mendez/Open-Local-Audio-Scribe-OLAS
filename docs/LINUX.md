# Building and testing OLAS on Linux

For **installing** a release, see [README-LINUX.md](../README-LINUX.md). This
page is for working on the source.

---

## Dependencies

```bash
# Arch / CachyOS
sudo pacman -S gcc cmake pkgconf libpulse gtk4

# Debian / Ubuntu
sudo apt install build-essential cmake pkg-config libpulse-dev libgtk-4-dev

# Fedora
sudo dnf install gcc cmake pkgconf-pkg-config pulseaudio-libs-devel gtk4-devel
```

`gtk4` is optional — without it you get the CLI only.

`libpulse` is **not** optional if you want live capture. A missing one is a build
error naming the install command, rather than a binary that silently hears
nothing.

---

## Build

```bash
cd linux
make whisper-deps      # clone + build the vendored whisper.cpp (slowest step)
make                   # CLI + window
```

Everyday targets:

```bash
make gtk          # require the GTK window
make no-gtk       # CLI only
make WITH_PULSE=0 # file capture only, for machines with no sound server
make clean
```

Binaries are self-contained: static archives, no `LD_LIBRARY_PATH`.

---

## Test

### 1. Unit tests (seconds)

```bash
cd linux
make test
```

Expect `180 checks, 0 failure(s)`. The same suite runs on macOS and Windows.

Under a sanitizer:

```bash
make clean
make WITH_PULSE=0 CFLAGS_C="-O1 -g -fsanitize=address,undefined -std=gnu11 -pthread" test
make clean
```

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
  ggml devices    : 1
  speech detector : energy gate (vad_enabled = no; no pause detection)
```

`--diagnose` does not load the model, so it cannot report whether the GGUF is
present — that comes from a normal run, as a `model` line.

### 4. The window

```bash
./olas2-gtk
```

With no model present it must open and show the reason as its first line rather
than exiting.

---

## Why there is a `whisper-deps` step

`tools/whisper.cpp` holds the Parakeet runtime, the ggml backends and the Silero
VAD — all three live in that one tree, so it is not an optional dependency.
It is cloned at a pinned commit rather than vendored, because parakeet.cpp's
tensor layout is tied to the model format: a newer whisper.cpp may not load the
shipped GGUF.

`make` refuses to run without it and tells you to run `make whisper-deps`.

---

## Troubleshooting

| Symptom | Fix |
| --- | --- |
| `libwhisper.a missing` | `make whisper-deps` |
| `libpulse development headers not found` | Install libpulse-dev / libpulse, or `make WITH_PULSE=0` |
| `GTK=1 but gtk4 pkg-config not found` | Install the GTK4 development headers, or `make no-gtk` |
| `speech model not found` | `./tools/fetch-models.sh` |
| `cannot query audio devices` | PipeWire-Pulse or PulseAudio is not running: `systemctl --user status pipewire-pulse` |
| Binary exits with a GLIBC version error | Built on a newer distro than you are running it on; rebuild locally |

---

## What to send if something fails

```bash
cd linux
./olas2 --diagnose > diag.txt 2>&1
./olas2 --wav ../tools/whisper.cpp/samples/jfk.wav --verbose >> diag.txt 2>&1
make test WITH_PULSE=0 >> diag.txt 2>&1; echo "exit=$?" >> diag.txt
uname -a >> diag.txt; cc --version | head -1 >> diag.txt
pkg-config --modversion gtk4 libpulse >> diag.txt 2>&1
```
