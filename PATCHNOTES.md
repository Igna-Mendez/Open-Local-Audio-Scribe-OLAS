# OLAS — engineering notes

Why some things are the way they are. Measurements were taken on the Linux
build of the same engine (Ryzen 5600X, real speech); the Windows build shares
the logic. For what the program is, see [README.md](README.md); for user-facing
changes per version, see [CHANGELOG.md](CHANGELOG.md).

These exist because the AI-written parts of this codebase have been
confidently wrong more than once, and only measurement caught it. Where a
number decided a design, the number is here.

---

## Things that are easy to get wrong

**`MOONSHINE_ORT_SINGLE_THREAD` is a boolean, not a thread count.** Setting it
to 1, 2, 4 or 8 all give exactly one thread. The only choice is set or unset.
Unset is ~37% faster (RTF 0.725 → 0.459 on Medium, 44 s), so it is left unset
and the pool is bounded with CPU affinity instead.

**The `ARCH_*` constants are enum ordinals, not a size ranking.** `ARCH_BASE`
is 1 and `ARCH_SMALL_STREAMING` is 4, but Base is 58M parameters against
Small's 123M — Base is the *lighter* model. Compare against
`ARCH_MEDIUM_STREAMING` directly. Using the ordinal ordering mis-classifies
community models.

**`CMAKE_RC_FLAGS` does not reach MSVC's `rc.exe`.** It drives windres only.
Per-source `INCLUDE_DIRECTORIES` is the compiler-agnostic way to add an
include path for a `.rc`. The MSVC build could not find `OLAS.ico` for a year
because of this, and it went unnoticed because windres was what got tested.

**The Moonshine docs and its CDN disagree, and the CDN wins.** Japanese
Small/Tiny *Streaming* is listed in the docs but 404s on
`download.moonshine.ai`; Japanese is community-only here. The HuggingFace
mirror (`FILES.tsv`) is also stale — it lists 16 specs and is missing most
non-English streaming models. The catalog in `tools/languages.tsv` was built
by probing, not by copying.

**Non-Latin scripts need `max_tokens_per_second = 13.0`.** Moonshine's
repetition guard counts tokens per second and cuts a segment when the count
looks impossible. Non-Latin tokenizers emit far more tokens for the same
speech, so the default truncates valid output mid-sentence. Set automatically
for ar/ja/ko/zh/uk.

**Resolve paths beside the executable, never against the working directory.**
Four separate bugs came from this: models, `olas-win.conf`, `olas-debug.log`
and the notes file were each looked up relative to wherever the process
started. `OLAS.bat` hides it because it does `cd /d "%~dp0"` first. The
language choice file was worse: the chooser wrote it to the repo root, the app
read it beside the exe, so a language change silently did nothing.

**Dictionaries corrupt output at useful sizes.** A `keyterms`/`context`
feature was removed after measurement: with ~920 terms, "Isabel" became
"Isabelle" and a finished sentence gained a phantom "la Clem" on the end. The
safe window is roughly 20 terms, too small to be worth a feature. The support
cost is real — several hundred unused terms measurably raise WER.

---

## Decisions with numbers behind them

### Per-model core split

Two models get separate core sets so their ONNX pools do not contend. On one
shared 4-core mask, Medium+Small left the slowest model at RTF ~0.95 — too
close to 1.0 to be safe. Split, ~0.81.

The split is applied at session-creation time, because that is when ONNX
Runtime sizes its pool, and the process widens back afterwards so capture and
UI are not confined to one model's cores. Do **not** use
`SetProcessAffinityMask` for this: it rewrites every thread's mask, including
the ORT workers just created, collapsing the split back into one shared set.

### Core assignment

The split is a product rule, not a machine calculation:

| you pick | mode | cores |
| -------- | ---- | ----- |
| one small model | Potato | 1 |
| two small models | Potato | 1 + 1 |
| one medium model | Normal | 3 |
| medium + small | Normal | 3 + 1 |
| two medium models | Normal | 2 + 2 |

Dual Small measured 1+1 vs 2+2 on 44 s of speech, three runs: 1+1 is
marginally faster (RTF 0.566 vs 0.574) and noticeably steadier (2+2 pairs
diverge, ~0.50 and ~0.65), for half the CPU. Hence 1+1 as the Potato default.
The machine's own core budget caps the total afterwards, with a floor of one
core per model.

### The audio queue is lossless and non-blocking

Two properties pulling opposite ways. **Never block**, because the capture
thread feeds every pane in turn, so one slow model would freeze capture and
starve both panes, and the backlog would grow without bound. **Never discard**,
because dropping the oldest chunk deletes speech. The queue therefore never
blocks, never drops, warns once past a 10 s backlog, and keeps a 60 s ceiling
purely as a memory guard.

### `transcription_interval` 0.5 → 1.0

The main CPU dial, and it does not change the transcript. Medium, 44 s of
audio: 69 s of wall clock at 0.5, 58 s at 2.0. Most of the work happens as
audio arrives, so a lower value bought barely any latency and cost extra
re-decodes.

### Shutdown

`close()` drains the backlog before stopping, and the backlog can be a
minute of audio. Decoding that on the thread that owns the message loop is
what made Windows report "not responding" on close. `abandon()` clears the
queue instead; the transcript for audio already processed is on screen and in
the notes file, so only the undecoded backlog is dropped.

---

## Known limitations, stated plainly

**The non-target pane produces nonsense.** Both models hear all audio, so the
pane for the language nobody is speaking emits fluent-looking gibberish. A
monolingual model fed the wrong language does not fail loudly — it maps the
phonemes onto its nearest words. Fixing this properly needs language
identification and its compute cost; see the LID work, below.

**No GPU path.** Moonshine's shipped library has no usable non-CPU execution
provider. Inference is CPU-only by design, not by omission.

**Accuracy figures are an upper bound.** Everything was measured on clean
16 kHz read speech. No phone-call bandwidth, no accented speech, no
overlapping speakers. An interpreter's call is harder than any test here.

---

## Language identification (abandoned)

A segment-level LID layer was built and dropped. The measurements are kept so
nobody repeats the work:

- The model is fine. Real English scores `p_en ≈ 0.9`; on clean, phone-bandwidth
  and silence-padded English the vote was correct in 16/16 windows tested.
- 1 s windows vote correctly only ~70% of the time, 2 s ~89%, 5 s ~96%.
  Windows below `lid_min_segment_seconds` are not usable.
- The blocker was integration, not accuracy. English audio still reached the
  Spanish model, and every isolated component checked out, so the fault was
  never pinned down. Rather than keep guessing, the approach was dropped in
  favour of the two-pane design.

---

## Earlier: 0.5 / 0.6

0.5 was the first public source release. 0.6 reworked performance. See the git
history for the detail.
