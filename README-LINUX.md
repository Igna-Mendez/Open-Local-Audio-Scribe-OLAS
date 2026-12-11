# OLAS 2.0.1 — Linux

Real-time, fully offline speech-to-text. Transcribes **what your machine is
playing** — a meeting, a video, a call — in 25 European languages. No account, no
API key, no telemetry, no network access at runtime.

**Requirements:** a working PipeWire or PulseAudio session. No extra software —
both expose a `.monitor` source for every output, and OLAS records that.

---

## Run it

```bash
./olas2-gtk     # window
./olas2         # terminal
```

Self-contained binaries: no `LD_LIBRARY_PATH`, no packages to install.

If audio is playing and no text appears, read the first line — it names the
source being captured. One containing `monitor` means it is hearing your
speakers.

---

## What it captures

| You want | Argument |
| --- | --- |
| System audio (default) | *(nothing)* |
| Microphone | `--device auto:input` |
| A specific monitor | `--device alsa_output.pci-0000_00_1f.3.analog-stereo.monitor` |
| A WAV file | `--wav file.wav` |

`./olas2 --list-devices` prints every capturable monitor source.

---

## Two builds in this folder

| File | What it is |
| --- | --- |
| `olas2-gtk` | the window |
| `olas2` | the terminal version — same engine |

The terminal build is the one to use over SSH, in a compositor-less session, or
for scripting.

---

## Settings

`olas2.conf` sits next to the binaries. Every key is optional; delete it to
restore defaults.

`./olas2 --diagnose` prints the hardware probe, the thread plan and the settings
actually in effect — including which speech detector is running.

Voice detection (Silero) is **off by default**: the energy gate needs no model
file and gives continuous output. Turn it on in Options, or with
`vad_enabled = yes`, for better line breaks on speech over music. Restart needed.

---

## Where the models are looked for

`olas2` and `olas2-gtk` look for `models/` **relative to the current working
directory** — not to the binary's own location.

```
cd ~/Downloads/OLAS2-linux      # the folder holding olas2 and models/
./olas2                         # works

cd ~
~/Downloads/OLAS2-linux/olas2   # "model not found"
```

Note this differs between the two Linux builds: the **GUI** additionally tries
`../models/` and `../../models/`, so it still finds a `models/` in the parent
directory. The **terminal build does not** — it only checks the working
directory.

Absolute paths are used as given, so `--model /path/to/model.gguf` always wins.

---

## If something is wrong

| Symptom | Fix |
| --- | --- |
| Window opens, nothing appears | Check the first line in the pane — it names the problem |
| `speech model not found` | `models/` must be in the **current directory** when you launch. Run `./olas2` from the folder that contains it — see Where the models are looked for, below |
| `cannot query audio devices` | PipeWire/PulseAudio is not running — check `pactl info` |
| No monitor sources found | `pactl list sinks` — there must be an output to mirror |
| Nothing transcribed while audio plays | `./olas2 --list-devices`, then pass the right `--device` |
| Clicks or dropouts | `--chunk-ms 20`, or raise `--threads` |

---

## Engine

Parakeet TDT 0.6B v3, one ~640 MB model, 25 languages detected per line and
tagged `[spa]` / `[eng]` in the same transcript. Roughly 0.10–0.15 RTF on four
cores — a minute of audio in 6–9 seconds. CPU only; no GPU, no fan spin-up.

Whisper runs automatically as a fallback for the 74 languages Parakeet does not
cover. Nothing to configure.

MIT licensed. Nothing leaves your machine.
