# OLAS 2.0.1 — Windows

Real-time, fully offline speech-to-text. Transcribes **what your PC is playing** —
a meeting, a video, a call — in 25 European languages, and never sends a byte off
the machine.

**Requirements:** Windows 10 or 11, 64-bit. Nothing to install.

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

Windows specifically:

- Sound capture is built in — no driver, no extra software.
- Bundles the model: unpack and run.
- A console build (`olas2c.exe`) is included for scripting or a machine with no
  desktop session.

---

## Run it

```
OLAS2.bat
```

or double-click `olas2.exe`.

If audio is playing and no text appears, read the first line in the window — it
names the source being captured. A loopback device means it is hearing your
speakers; if it says microphone, you are recording the room instead.

---

## Two builds in this folder

| File | What it is |
| --- | --- |
| `olas2.exe` | the window |
| `olas2c.exe` | the console version — same engine, no window |

---

## Where the models are looked for

The model path is resolved **against the folder holding the exe**, so it works
from any working directory:

```
C:\Users\you\Desktop\OLAS2-win64\olas2.exe
C:\Users\you\Desktop\OLAS2-win64\models\parakeet-tdt-0.6b-v3-q8_0.gguf
```

That is what makes `OLAS2.bat` and a desktop shortcut work regardless of where
they are started from. `--model C:\path\to\model.gguf` always wins.

---

## Settings

`olas2.conf` sits next to the exe. Every key is optional; delete it to restore
defaults. `olas2c.exe --diagnose` prints the settings actually in effect.

Voice detection (Silero) is **off by default**: the energy gate needs no model
file and gives continuous output. Turn it on in Options, or with
`vad_enabled = yes`, for better line breaks on speech over music. Restart needed.

To capture the microphone instead of system audio, use `--device auto:input`.

---

## Troubleshooting

| Symptom | Fix |
| --- | --- |
| Window opens, nothing appears | Read the first line in the pane — it names the problem |
| `speech model not found` | `models\` must sit in the same folder as `olas2.exe` |
| No text while audio plays | `olas2c.exe --list-devices`, then pass the right `--device` |
| Clicks or dropouts | `--chunk-ms 20`, or raise `--threads` |
| The app will not start | Re-unpack the archive — a partial extraction is the usual cause |

---

MIT licensed. Nothing leaves your machine.

OLAS was written by a human developer working with AI coding assistants. The
inference itself is fully on-device — no model service is involved at runtime.
