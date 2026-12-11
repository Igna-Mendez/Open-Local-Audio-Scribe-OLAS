# OLAS2 — build-hazard and audio-path audit

Repo: `~/Olas2/olas2` @ `main`. Legacy repos read-only, not modified.
Date: 2026-12-11

Two separate audits, per the request:

1. **Build-time hazards** — bugs of the same class as the `unistd.h`, `extern "C"`
   and `OLAS.rc` finds.
2. **Audio-capture and engine constraints** — anything that could stop the model
   hearing audio or printing text, across all three ports.

An honest note up front: item 2 is where I nearly filed two false alarms. Both
are written up below, because a report that only lists confirmed bugs hides how
much of the confidence came from the wrong fixtures.

---

# Part 1 — Build-time hazards

## 1.1 FOUND AND FIXED: MSVC OpenMP reintroduces the DLL dependency `/MT` removed

**Severity: high — would have re-broken the ordinal-345 fix on a clean machine.**

`ggml` defaults `GGML_OPENMP` to `ON`
(`ggml/CMakeLists.txt:247`) and when enabled does
`target_link_libraries(ggml-cpu PRIVATE OpenMP::OpenMP_CXX)`
(`ggml/src/ggml-cpu/CMakeLists.txt:78-79`).

Under MSVC that target resolves to `/openmp`, whose runtime is **`vcomp140.dll`**
— a member of the Visual C++ Redistributable. So the `/MT` static-runtime fix
from earlier would have been silently undone: `olas2.exe` would import
`vcomp140.dll` instead of `vcruntime140.dll` and fail on a clean machine in
exactly the same way, except the offending DLL is one nobody remembers to
install.

Nothing in `windows/CMakeLists.txt` set it, so it was ON by default. The MinGW
branch was unaffected because it pins `libgomp.a` statically — a different
mechanism, already handled.

Fix (`windows/CMakeLists.txt`, before `add_subdirectory(WHISPER_DIR)`):

```cmake
if(MSVC)
    set(GGML_OPENMP OFF CACHE BOOL "" FORCE)
endif()
```

Verified: MinGW configure still shows `GGML_OPENMP:BOOL=ON` (correct — the guard
is MSVC-only and should not affect it), build 0 errors, 180/180 tests.

## 1.2 FOUND AND FIXED: out-of-bounds read in `olas_parse_double`

**Severity: medium — UB reachable from a user's config file.**

`core/util.c:91`, the decimal-comma normaliser:

```c
if (c == 0x2C && isdigit((unsigned char)s[i - 1]) && ...)
```

When the value *starts* with a comma, `i == 0` and `s[-1]` is read — one byte
before the string literal.

Reproduced under AddressSanitizer:

```
ERROR: AddressSanitizer: global-buffer-overflow
  #0 olas_parse_double core/util.c:91
READ of size 1
```

Triggers on `vad_threshold = ,50` or a truncated `0,50`. It cannot produce a
wrong value (the read is only tested with `isdigit`), so it was never a
value-corruption bug — but it is undefined behaviour, and it aborts a
sanitizer or hardened build.

Fixed by adding `i > 0`. Re-verified under ASan: clean, and all seven separator
cases still parse correctly (`0,50`→0.5, `3,0`→3, `0.50`→0.5, `es,en`→rejected).

## 1.3 CHECKED AND CLEAN

Run against every translation unit that compiles for Windows (23 of them):

| Hazard | Result |
|---|---|
| Unguarded POSIX headers (`unistd.h`, `pthread.h`, `sys/*`, `dirent.h`, …) | 0 — `core/probe.c` and `core/threads.h` already guarded; `core/util.c` was the only offender and is fixed |
| `-Wall -Wextra -Werror` on all Windows TUs (MinGW) | Only two benign `WIN32_LEAN_AND_MEAN` redefinitions (the CMake target defines it, the file defines it again). Not errors in a normal build |
| C99 designated initialisers / compound literals in `.c` | 0 |
| Variable-length arrays (MSVC has none) | 0 |
| C++ headers included from C | 0 |
| `strdup`/`strcasecmp`/`strncasecmp`/`strtok_r`/`gmtime_r` (MSVC lacks these names) | 0 |
| `localtime_r` | 1 — correctly inside `#ifndef _WIN32` with `localtime_s` for Windows |
| Exceptions thrown across the C boundary | 0 |
| `extern "C"` present in shared headers | 33 occurrences across `core/`, `engine/`, `windows/src/platform/` |

## 1.4 NOTED, NOT CHANGED

**`pipeline_run()` dereferences `err` without a NULL check** (`engine/pipeline.c:364`):
`err[0] = '\0'` inside the loop, while line 354 correctly guards `if (err)`.

All five current callers pass a real buffer, so it is latent. Fixing it is a
one-line `if (err && err_sz)` but it is a behaviour-adjacent change and you did
not ask for one. Say the word.

**`windows/olas2.conf` has drifted from `linux/olas2.conf`.** Differences that
matter:

| Key | linux/macos | windows |
|---|---|---|
| `vad_enabled` | `yes` | **absent → energy gate** |
| `vad_threshold` | `0,50` | `0.50` |
| `vad_max_speech_s` | `3,0` | `5.0` |
| `font_pt` | `11` | `13` |

So Windows ships **without** Silero while Linux and macOS ship **with** it.
Given the separate measurement that Silero materially improves speech-over-music,
this looks unintentional rather than chosen. It is a config decision, so I have
not touched it.

---

# Part 2 — Audio capture and engine constraints

## 2.1 What I actually exercised

Not a code read — real inference, real models, real audio, on the rebuilt Linux
binary. Models borrowed read-only from the legacy Linux repo.

```
jfk.wav (real speech), VAD = Silero:
  [eng] And so, my fellow Americans.
  [eng] Ask not.
  [eng] What your country can do for you, ask what you can do for
  3 line(s), 0 error(s)

jfk.wav (real speech), VAD = energy gate (the shipped Windows default):
  [eng] And so, my fellow Americans.
  [eng] Ask not.
  [eng] What your country can do for you, ask what you can do for
  3 line(s), 0 error(s)

jfk.wav resampled to 44.1 kHz (the rate a system-audio capture actually runs at):
  [eng] And so, my fellow Americans.
  [eng] Ask not!
  [eng] What your country can do for you, ask what you can do for
  [??] your country.
  4 line(s), 0 error(s)
```

**Both VAD modes work. Resampling works. The engine prints text.**

## 2.2 Frame accounting: verified exact, both paths

The single most likely silent-failure mechanism would be a mismatch between how
many probabilities the VAD produces and how much audio the segmenter advances
per step. `vad.c` steps by `round(prob_frame_s * 16000)`; `pipeline.c` computes
`n_frames` independently. If they disagree the timeline drifts and speech is
never accumulated.

Measured (scripted, exact arithmetic):

```
energy gate, per 512-sample window:
  audio handed to segmenter : 512
  energy frame length       : 128
  probs produced            : 4
  eff_frame vad.c steps by  : 128
  audio covered by 4 steps  : 512        -> exact
  cumulative drift at 1/10/60/600 s      -> 0 samples, 0.0%

silero path: 1 prob over 512 samples, eff_frame 512  -> exact
```

No drift. The divisor search in `pipeline.c` (largest divisor of 512 that is
≤ 160 → 128) exactly matches what `vad.c` reconstructs. That is genuinely
well-constructed and is why the earlier comment about the 320-sample bug is
now stale safety.

## 2.3 Capture contract: consistent across all three ports

`engine/pipeline.c` calls six `olas_capture_*` functions unconditionally. Each
port defines all of them (checked mechanically, not by eye):

| symbol | linux | macos | windows |
|---|---|---|---|
| `olas_capture_open` | ✓ | ✓ | ✓ |
| `olas_capture_read` | ✓ | ✓ | ✓ |
| `olas_capture_chunk_samples` | ✓ | ✓ | ✓ |
| `olas_capture_close` | ✓ | ✓ | ✓ |
| `olas_capture_source_name` | ✓ | ✓ | ✓ |
| `olas_capture_is_input` | ✓ | ✓ | ✓ (added this session) |

Sample format is 16 kHz mono s16 on all three:
- Linux requests `PA_SAMPLE_S16LE / rate / 1ch` and lets Pulse resample.
- macOS and Windows go through miniaudio with `dc.sampleRate = 16000`, `s16`, `1ch`,
  and miniaudio resamples/downmixes from the endpoint's native rate.
- `--wav` path linear-resamples and averages channels
  (`capture_file.c:138`, `c->step = rate / 16000`).

## 2.4 The WASAPI loopback stall bug is genuinely fixed

The historical "opened the program, then played audio, console printed stopped"
bug lived here. The current code is correct:

```c
if (GetTickCount() - t0 > budget_ms) {
    /* NOT AN ERROR. Loopback produces nothing until something is playing... */
    memset(dst, 0, samples * sizeof(int16_t));
    return 0;
}
```

Silence returns a zero-filled chunk with success, so `pipeline_run` keeps
polling instead of terminating. And `ma_device_type_loopback` is correctly
requested for system audio (`capture_wasapi.c:269`), with `pPlayback device ID
NULL` meaning "default output". Correct.

## 2.5 Engine selection fails loudly, not silently

`engine.c` will not produce silence without saying so: if the requested language
is outside Parakeet's 25, it prints a warning and switches to Whisper; if no
engine covers it, it warns that segments may come back empty. `decode_worker`
increments `stats.errors`, emits an `on_status` line with the reason, and keeps
going rather than dying.

## 2.6 TWO FALSE ALARMS I raised and then disproved

Recording these because the report is more useful if it shows where I was wrong.

**"Zero lines from real speech."** My first run produced `0 line(s)`. Cause: a
stale `/tmp/olas2.conf` left from an earlier session
(`vad_min_silence_ms = 500`, `vad_max_speech_s = 30`) was being picked up from
the *current directory* and overriding the defaults. Re-run from a clean
directory: 3 lines, correct text. **Not a bug** — but it is a real usability
trap: the program reads `olas2.conf` from cwd, so running it from an unexpected
directory silently changes behaviour. `--diagnose` does show it
(`-> effective : silence wait 500 ms ... (from config)`), which is the right
design.

**"Garbage output: `Mm, mm, mm` on real speech."** My fixture
`/tmp/test_speech.wav` turned out to be a synthetic alternating tone (rms
alternating 5580/4172 every second), not speech. `Mm` is a defensible output for
a buzzing tone. **Not a bug** — a bad test file.

## 2.7 Residual risk — what I could NOT test

Being explicit about the boundary of this audit:

- **No live capture was tested on any platform.** Everything above is `--wav`.
  WASAPI loopback, PulseAudio monitor sources and Core Audio need real audio
  hardware and a desktop session; this box has none. The loopback *code* is
  correct by inspection, and the historical bug in it is fixed, but "it hears a
  live desktop" remains unverified here.
- **macOS was not compiled.** No Darwin toolchain. Its capture layer is
  C/Objective-C with no C++ boundary, so the class of bug found in Part 1 cannot
  occur there, and its `capture.h` contract is complete — but that is static
  reasoning, not a build.
- **MSVC was not run.** All Windows conclusions are from MinGW-w64 plus the
  `/MT` and `GGML_OPENMP` reasoning. The OpenMP fix in particular is reasoned
  from MSVC's documented runtime (`vcomp140.dll`), not observed.

## 2.8 One config constraint that will bite a real user

The energy gate maps RMS over 100..2000 (`pipeline.c`, energy-gate branch).
Real speech sits at 300–12000. **Every realistic input therefore scores 1.0**,
so with Silero off the gate is effectively always OPEN — meaning no pause is
ever detected by energy alone and utterances close only on
`vad_max_speech_s`.

This is the same measurement recorded earlier: the energy gate is not a speech
detector, it is a "not digital silence" detector. With `vad_enabled = yes`
(Linux/macOS shipped default) Silero handles it properly. With it absent
(Windows shipped default) the program still prints text — verified above — but
it is relying on the line cap rather than on speech detection. That is the one
constraint I would want you to make a deliberate decision about, and it is why
the config divergence in 1.4 matters more than its size suggests.
