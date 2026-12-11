# OLAS 2.0.1 — macOS

Real-time, fully offline speech-to-text. Transcribes **what your Mac is playing**
— a meeting, a video, a call — in 25 European languages. No account, no API key,
no telemetry, no network access at runtime.

**Requirements:** macOS on Apple silicon or Intel, plus a loopback driver
(Below). Models are included in this archive.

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

`./olas2 --list-devices` should list **BlackHole 2ch** by name.

At startup the first line names the source being captured. One containing
`BlackHole` means it is hearing your Mac's audio; `[MICROPHONE]` means it is
recording the room instead.

---

## Changing the volume — read this first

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

## Known issue: the window has no titlebar

On some macOS setups the window cannot be moved or resized and has no
traffic-light buttons. GTK4's macOS backend is not giving it a standard window
frame, and no setting in OLAS changes that.

Workarounds:

1. `brew install --cask xquartz`, log out, then `GDK_BACKEND=x11 ./olas2-gtk` —
   the X11 backend draws its own frame
2. `brew install --cask rectangle` to snap and resize it
3. Use `./olas2` — the terminal build, no window to size

---

## Settings

`olas2.conf` sits next to the binaries. Every key is optional; delete it to
restore defaults.

`./olas2 --diagnose` prints the hardware probe, the thread plan and the settings
actually in effect — including which speech detector is running and whether the
Metal backend registered.

Voice detection (Silero) is **off by default**: the energy gate needs no model
file and gives continuous output. Turn it on in Options, or with
`vad_enabled = yes`, for better line breaks on speech over music. Restart needed.

---

## Where the models are looked for

Both `olas2` and `olas2-gtk` look for `models/` **relative to the current
working directory** — not to the binary's own location.

```
cd ~/Downloads/OLAS2-macos          # the folder holding olas2 and models/
./olas2-gtk                        # works

cd ~
~/Downloads/OLAS2-macos/olas2-gtk   # "speech model not found"
```

The search order for the default model is, in this order:

1. `models/parakeet-tdt-0.6b-v3-q8_0.gguf`
2. `../models/parakeet-tdt-0.6b-v3-q8_0.gguf`
3. `../../models/parakeet-tdt-0.6b-v3-q8_0.gguf`

Step 2 is why running `./olas2` from a `bin/` subfolder still finds a `models/`
sitting beside it in the parent, which is how the release archive is laid out if
you keep the binaries in a subfolder.

Absolute paths are used as given, so `--model /path/to/model.gguf` always wins.

---

## If something is wrong

| Symptom | Fix |
| --- | --- |
| Window opens, nothing appears | Check the first line in the pane — it names the problem |
| BlackHole not in `--list-devices` | Log out and back in; it is a driver |
| Audio plays, nothing transcribed | BlackHole's **Input** meter in Audio MIDI Setup must move |
| Multi-Output Device shows `0 salidas` | Delete it, recreate it, tick BlackHole then speakers, `sudo killall coreaudiod` |
| `speech model not found` | `models/` must be in the **current directory** when you launch. Run `./olas2` from the folder that contains it — see Where the models are looked for, below |
| `Gtk-WARNING` / `gdk_surface_thaw_updates` | GTK4-on-macOS noise, harmless |

---

## Engine

Parakeet TDT 0.6B v3, one ~640 MB model, 25 languages detected per line and
tagged `[spa]` / `[eng]` in the same transcript. Roughly 0.10–0.15 RTF on four
cores. CPU only, with Metal available for ggml.

Whisper runs automatically as a fallback for the 74 languages Parakeet does not
cover. Nothing to configure.

MIT licensed. Nothing leaves your machine.
