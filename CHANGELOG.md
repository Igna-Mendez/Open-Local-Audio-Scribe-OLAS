# OLAS — changelog

Newest first. For what the program is and how to use it, see
[README.md](README.md). For the measurements and reasoning, see
[PATCHNOTES.md](PATCHNOTES.md).

---
## 1.6

**Languages**

- **Choosing a language now works.** The chooser downloaded the models and
  wrote its choice, but wrote it to the repo folder while the program read it
  beside the executable, so OLAS started in English and Spanish regardless.
- **A fresh install can load its own models.** 1.2 renamed the model folders
  but left the default lookup using the old names, so a normal start found
  nothing. Only the chooser path worked, which is why it went unnoticed.
- **Models are found however you launch it.** Starting the program from the
  build folder reported a missing path; every file is now looked up beside the
  executable.
- **Ten languages**, and non-Latin scripts (Arabic, Japanese, Korean, Mandarin,
  Ukrainian) get the wider decoder limit they need to avoid being cut off
  mid-sentence. English and Spanish ship in the zip.

**Choosing what to run**

- **Pick the model from inside the program.** Options → Pane 1/2 model lists
  what you have downloaded. Adding a language is still the external chooser's
  job.
- **Single-model mode.** Set a pane to None and the other takes the whole
  window; Collapse and Decouple are hidden, since with one pane there is
  nothing to collapse away from or decouple.
- **Lines say which model made them:** `[en-med]`, `[ar-small]`, not `[en]`.

**Overhead**

- **Normal and Potato are no longer a separate setting.** The model decides
  the mode, so the two cannot contradict each other:

  | you pick | mode | cores |
  | -------- | ---- | ----- |
  | one small model | Potato | 1 |
  | two small models | Potato | 1 + 1 |
  | one medium model | Normal | 3 |
  | medium + small | Normal | 3 + 1 |
  | two medium models | Normal | 2 + 2 |

**Window**

- **Collapsing a pane no longer leaves empty space,** and the expand button is
  where you would look for it rather than stranded to one side.
- **The window can be made small.** The minimum was 900×500 — most of a
  1366×768 laptop screen — and is now 320×200.

**Notes**

- One `CHANGELOG.md` replaces the per-version notes files.
- Documented that OLAS needs the **Visual C++ Redistributable**, which is the
  usual cause of "double-clicking does nothing".

## 1.2

- **Ten languages.** Run `ChangeLanguage.cmd`, pick two, and OLAS downloads and
  uses them. English and Spanish still ship in the zip.
- **Non-Latin scripts work** — Arabic, Japanese, Korean, Mandarin and Ukrainian
  need a wider decoder limit, which OLAS now sets.
- **Clearer model folder names:** `english-stream-medium` rather than
  `medium-streaming-en`.

## 1.1

- **Normal and Potato modes**, chosen on first run.
- **Steadier under load** — transcripts keep up on long stretches of speech.
- **Closes cleanly** instead of hanging on a backlog of audio.
- **A proper icon.**
- **The update check stopped crying wolf** — it compared the release tag
  against the git branch name, so it announced an update every launch.

## 0.5 / 0.6

0.5 was the first public source release; 0.6 reworked performance. See the git
history.
