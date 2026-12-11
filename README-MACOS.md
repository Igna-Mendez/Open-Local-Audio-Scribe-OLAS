# OLAS 2.0.1 — macOS

Real-time, fully offline speech-to-text. Transcribes **what your Mac is playing**
— a meeting, a video, a call — in 25 European languages, and never sends a byte
off the machine.

**Requirements:** macOS on Apple silicon or Intel, plus a free loopback driver
(step 1 below).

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

macOS specifically:

- **This is the first macOS release.** OLAS was Windows- and Linux-only before.
- Apple silicon and Intel, native ARM64 build.
- Metal is used for the ggml backends where available.
- A GTK4 window and a terminal build, same engine.

---

## 1. Install BlackHole (one time)

macOS cannot record its own output, so a loopback driver is needed:

```bash
brew install --cask blackhole-2ch
```

Then **log out and back in** — it is a driver, loaded at login.

---

## 2. Route audio through it

**Do not select "BlackHole 2ch" as your output** — you would hear nothing. Use a
Multi-Output Device so audio reaches your speakers *and* BlackHole.

1. Open **Audio MIDI Setup** (`/Applications/Utilities`)
2. **`+`** at the bottom-left → **Create Multi-Output Device**
3. Tick **Use** for **BlackHole 2ch** *and* your speakers/headphones
4. Drift Correction: **BlackHole off**, **speakers on**
5. Right-click it → **Use This Device For Sound Output**

---

## 3. Run it

```bash
./olas2-gtk     # window
./olas2         # terminal
```

`./olas2 --list-devices` should list **BlackHole 2ch** by name. At startup the
first line names the source being captured — one containing `BlackHole` means it
is hearing your Mac's audio; `[MICROPHONE]` means it is recording the room.

---

## Changing the volume

**macOS cannot change the volume of a Multi-Output Device.** The menu-bar slider
is greyed out and the keys do nothing. This is Core Audio, not OLAS.

Also: BlackHole is fed **pre-volume** audio, so turning the speakers down does
not change what OLAS hears — usually what you want.

What works, cheapest first:

1. **Hardware volume** on your headphones or interface — usually still works
2. **App-level volume** in the browser or player
3. **Add your headphones as a second member** of the Multi-Output Device — often
   restores the slider
4. Switch output away, set the volume, switch back

---

## Where the models are looked for

Both builds look for `models/` **relative to the current working directory**:

```
cd ~/Downloads/OLAS2-macos      # the folder holding olas2 and models/
./olas2-gtk                     # works
```

They also try `../models/` and `../../models/`, so a `models/` in the parent
folder is still found. `--model /path/to/model.gguf` always wins.

---

## Settings

`olas2.conf` sits next to the binaries. Every key is optional; delete it to
restore defaults. `./olas2 --diagnose` prints the settings actually in effect.

Voice detection (Silero) is **off by default**: the energy gate needs no model
file and gives continuous output. Turn it on in Options, or with
`vad_enabled = yes`, for better line breaks on speech over music. Restart needed.

To capture the microphone instead of system audio, use `--device auto:input`.

---

## Known issue: the window has no titlebar

On some macOS setups the window cannot be moved or resized and has no
traffic-light buttons. The toolkit's macOS backend does not always give it a
standard window frame.

Workarounds:

1. `brew install --cask xquartz`, log out, then `GDK_BACKEND=x11 ./olas2-gtk`
2. `brew install --cask rectangle` to snap and resize it
3. Use `./olas2` — the terminal build, no window to size

---

## Troubleshooting

| Symptom | Fix |
| --- | --- |
| Window opens, nothing appears | Read the first line in the pane — it names the problem |
| BlackHole not in `--list-devices` | Log out and back in; it is a driver |
| Audio plays, nothing transcribed | BlackHole's **Input** meter in Audio MIDI Setup must move |
| Multi-Output Device shows `0 salidas` | Delete it, recreate it, tick BlackHole then speakers, `sudo killall coreaudiod` |
| `model not found` | Run from the folder containing `models/` |
| `Gtk-WARNING` / `gdk_surface_thaw_updates` | GTK4-on-macOS noise, harmless |

MIT licensed. Nothing leaves your machine.

OLAS was written by a human developer working with AI coding assistants. The
inference itself is fully on-device — no model service is involved at runtime.
