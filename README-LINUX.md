# OLAS 2.0.1 — Linux

Real-time, fully offline speech-to-text. Transcribes **what your machine is
playing** — a meeting, a video, a call — in 25 European languages, and never
sends a byte off the machine.

**Requirements:** a running PipeWire or PulseAudio session. Nothing to install —
both expose a `.monitor` source for every output, and OLAS records that.

---

## What's new in 2.0

**Parakeet TDT 0.6B v3 replaces Moonshine.**

- **One model, 25 European languages, detected automatically.** No per-language
  model switching. A Spanish line is tagged `[spa]`, an English one `[eng]`, in
  the same transcript.
- **Roughly 5× faster.** About 0.10–0.15 RTF on four cores — a minute of audio in
  6–9 seconds. CPU only: no GPU, no fan spin-up, flat memory.
- **More accurate** on numbers, punctuation and long words, which is the main
  reason for the switch.
- **Whisper remains** as an automatic fallback for the 74 languages Parakeet does
  not cover. Nothing to configure; it takes over when needed.
- **No more Start/Stop.** OLAS always listens. Close the window to stop it; the
  transcript file is kept.
- **Spoken numbers become numerals** — "six nine two one" → `6921`.

Linux specifically:

- Package-free binaries: no `LD_LIBRARY_PATH`, nothing to install.
- A GTK4 window and a terminal build, same engine.
- Ships with OLAS 2.0.1 for the first time — previously Linux-only OLAS 1.1.

---

## Run it

```bash
./olas2-gtk     # window
./olas2         # terminal
```

If audio is playing and no text appears, read the first line — it names the
source being captured. One containing `.monitor` means it is hearing your
speakers.

---

## Two builds in this folder

| File | What it is |
| --- | --- |
| `olas2-gtk` | the window |
| `olas2` | the terminal version — same engine |

The terminal build is the one to use over SSH, in a compositor-less session, or
for scripting.

---

## Where the models are looked for

Both builds look for `models/` **relative to the current working directory**:

```
cd ~/Downloads/OLAS2-linux      # the folder holding olas2 and models/
./olas2                         # works
```

Run it from somewhere else and you will get `model not found`. The GUI also
tries `../models/` and `../../models/`; the terminal build does not.
`--model /path/to/model.gguf` always wins.

---

## Settings

`olas2.conf` sits next to the binaries. Every key is optional; delete it to
restore defaults. `./olas2 --diagnose` prints the settings actually in effect.

Voice detection (Silero) is **off by default**: the energy gate needs no model
file and gives continuous output. Turn it on in Options, or with
`vad_enabled = yes`, for better line breaks on speech over music. Restart needed.

To capture the microphone instead of system audio, use `--device auto:input`.

---

## Troubleshooting

| Symptom | Fix |
| --- | --- |
| Window opens, nothing appears | Read the first line in the pane — it names the problem |
| `model not found` | Run from the folder containing `models/` |
| `cannot query audio devices` | PipeWire/PulseAudio is not running — check `pactl info` |
| No monitor sources found | `pactl list sinks` — there must be an output to mirror |
| Nothing transcribed while audio plays | `./olas2 --list-devices`, then pass the right `--device` |
| Clicks or dropouts | `--chunk-ms 20`, or raise `--threads` |
| GLIBC version error | Built against a newer distro than you run; use the build for your release |

MIT licensed. Nothing leaves your machine.

OLAS was written by a human developer working with AI coding assistants. The
inference itself is fully on-device — no model service is involved at runtime.
