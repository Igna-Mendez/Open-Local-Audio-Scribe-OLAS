# OLAS 2.0.1 — Windows

Real-time, fully offline speech-to-text. Transcribes **what your PC is playing** —
a meeting, a video, a call — in 25 European languages. No account, no API key, no
telemetry, no network access at runtime.

**Requirements:** Windows 10 or 11, 64-bit. No install, no runtime to add.

---

## Run it

```
OLAS2.bat
```

or double-click `olas2.exe`. Models are included in this archive.

If audio is playing and no text appears, read the first line in the window — it
names the source being captured. A loopback device means it is hearing your
speakers. If it says microphone, you are recording the room instead.

---

## What it captures

WASAPI loopback of the default output device — built into Windows, no extra
driver. To capture the microphone instead, use `--device auto:input`.

| You want | Argument |
| --- | --- |
| System audio (default) | *(nothing)* |
| Microphone | `--device auto:input` |
| A specific device | `--device "Speakers (Realtek...)"` |
| A WAV file | `--wav path\to\file.wav` |

`olas2c.exe --list-devices` prints everything capturable.

---

## Two builds in this folder

| File | What it is |
| --- | --- |
| `olas2.exe` | the window |
| `olas2c.exe` | the console version — same engine, no window |

The console build is the one to use for scripting, or on a machine with no
working desktop session.

---

## Settings

`olas2.conf` sits next to the exe. Every key is optional; delete it to restore
defaults.

`olas2c.exe --diagnose` prints the hardware probe, the thread plan and the
settings actually in effect — including which speech detector is running.

Voice detection (Silero) is **off by default**: the energy gate needs no model
file and gives continuous output. Turn it on in Options, or with
`vad_enabled = yes`, for better line breaks on speech over music. Restart needed.

---

## Where the models are looked for

On Windows the model path is resolved **against the folder holding the
exe**, not the current directory. So this works from any working directory:

```
C:\Users\you\Desktop\OLAS2-win64\olas2.exe
C:\Users\you\Desktop\OLAS2-win64\models\parakeet-tdt-0.6b-v3-q8_0.gguf
```

```powershell
cd C:\
C:\Users\you\Desktop\OLAS2-win64\olas2.exe    # still finds models\
```

That is what makes `OLAS2.bat` and a desktop shortcut work regardless of where
they are started from.

Absolute paths are used as given, so `--model C:\path\to\model.gguf` always
wins.

---

## If something is wrong

| Symptom | Fix |
| --- | --- |
| Window opens, nothing appears | Check the first line in the pane — it names the problem |
| `speech model not found` | `models\` must sit in the same folder as `olas2.exe` — see Where the models are looked for, below |
| No text while audio plays | `olas2c.exe --list-devices`, then pass the right `--device` |
| Clicks or dropouts | `--chunk-ms 20`, or raise `--threads` |
| The app will not start at all | Re-download — a partly extracted archive is the usual cause |

---

## Engine

Parakeet TDT 0.6B v3, one ~640 MB model, 25 languages detected per line and
tagged `[spa]` / `[eng]` in the same transcript. Roughly 0.10–0.15 RTF on four
cores — a minute of audio in 6–9 seconds. CPU only; no GPU, no fan spin-up.

Whisper runs automatically as a fallback for the 74 languages Parakeet does not
cover. Nothing to configure.

MIT licensed. Nothing leaves your machine.
