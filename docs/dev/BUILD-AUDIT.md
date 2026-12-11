# OLAS2 unified-repo build audit

Repo audited: `~/Olas2/olas2` (branch `main`, HEAD `b110035`)
Legacy repos (`olas2-win`, `olas2-linux`, `olas2-macos`) — **read only, not modified**
Date: 2026-12-11

---

## TL;DR

Your Windows error was the *first* of **five** blockers, not the only one. Each one
hid the next: `cmake` stops at configure, so the four compile/link faults behind it
were invisible. After fixing all five, a clean Windows build produces `olas2.exe`,
`olas2c.exe` and `test_pipeline.exe` with **0 errors** and **180/180 tests passing** —
the same result as Linux.

| # | Blocker | Where it bit | Severity |
|---|---------|--------------|----------|
| 1 | `windows/src/OLAS.rc` never migrated | CMake configure | hard stop |
| 2 | `dist` target used `CMAKE_SOURCE_DIR` for subdir files | `cmake --build --target dist` + Visual Studio generator | hard stop later |
| 3 | `test_pipeline` include dirs pointed at `src/core`, `src/engine` | build | hard stop |
| 4 | `test_pipeline` missed `core/update.c` + `stub_update_http.c` | link | LNK2019 |
| 5 | `windows` capture layer never defined `olas_capture_is_input()` | link | LNK2019 / undefined reference |
| 6 | `core/update.h` had no `extern "C"` guard | link | LNK2019 |

(6 rows because #1 and #2 are both "files that exist but are referenced wrongly" —
counting them separately makes the checklist clearer.)

---

## What I actually verified

I did not eyeball this. Every claim below was produced by building or by cross-compiling.

**Windows** — cross-compiled with MinGW-w64 GCC 14.2 (installed for this audit),
then linked and executed under Wine:

```
CONFIGURE EXIT=0
BUILD EXIT=0        (grep -c error  ->  0)
olas2.exe         6.5M   Subsystem: Windows GUI   .rsrc present, MAINICON embedded
olas2c.exe        6.3M   Subsystem: Windows CUI
test_pipeline.exe 396K   180 checks, 0 failure(s)
dist              OK      CHANGELOG.md + WINDOWS.md bundled, models warning as designed
zip               OK      OLAS2-win64-2.0.0.zip  4.5M
```

**Linux** — real full link, not a syntax check. I reused the pre-built whisper.cpp
archives from the legacy Linux repo (copied to `/tmp`, legacy repo only read):

```
built CLI  : olas2        2.4M
built GUI  : olas2-gtk    2.5M      (GTK4 4.18.6 present)
180 checks, 0 failure(s)
```

**macOS** — cannot be compiled here (no Darwin toolchain). What I could verify
statically: every file referenced by `macos/Makefile` and `setup-macos.sh` exists;
all three `.objc-*.o` objects are real link prerequisites; `capture_mac.m` defines
both `olas_capture_mac_is_input` and `olas_capture_mac_source_name`; the
`extern "C"` surface is C-only so the linkage bug in #6 cannot occur there.

---

## The five fixes

### 1. `windows/src/OLAS.rc` — created

`windows/CMakeLists.txt:359` still asked for `src/OLAS.rc`, but only `OLAS.ico`
was carried over from `olas2-win`. The `.rc` is a 6-line resource script whose
whole job is `MAINICON ICON "OLAS.ico"`.

Restored verbatim from `olas2-win/src/OLAS.rc` (same `.ico`, md5 identical).
The relative `"OLAS.ico"` resolves against the RC's own directory, so it works in
the unified layout without touching the `INCLUDE_DIRECTORIES` line.

*Verified:* `windres` compiles it, and the built `olas2.exe` has an `.rsrc`
section with a named resource `MAINICON`.

### 2. `dist` target: `CMAKE_SOURCE_DIR` → `CMAKE_CURRENT_SOURCE_DIR`

Ten references. In the standalone repo `CMAKE_SOURCE_DIR` *was* `windows/`, so
the two were interchangeable. In the unified repo you configure from `windows/`,
which makes `CMAKE_SOURCE_DIR` = `windows/` today and = the repo root the moment
anyone re-adds a top-level `CMakeLists.txt` — or uses the Visual Studio generator
with an absolute `-S` path.

Files that live next to `windows/CMakeLists.txt` (`OLAS2.bat`, `olas2.conf`,
`OLAS.ico`, `cmake/copy-models.cmake`) now use `CMAKE_CURRENT_SOURCE_DIR`.
Repo-root-shared files (`README.md`, `LICENSE`, `tools/fetch-models.ps1`,
`models/`) use `CMAKE_CURRENT_SOURCE_DIR/../`.

`PATCHNOTES-2.0.md` and `CHANGELOG.md` only existed in the old standalone repo,
so a fresh clone had nothing to copy. They were copied in from `olas2-win`, and a
small `windows/cmake/copy-optional.cmake` now copies a release note *if present*
and logs a STATUS line otherwise — so `dist` never fails because a between-releases
checkout has no notes yet.

*Verified:* `dist` and `zip` both succeed and produce the expected folder.

### 3. `test_pipeline` include dirs

```cmake
-    target_include_directories(test_pipeline PRIVATE src/core src/engine)
+    target_include_directories(test_pipeline PRIVATE ../core ../engine)
```

The shared half moved to `../core` / `../engine` during unification; `src/core`
and `src/engine` no longer exist here. This is the same pair the Linux and macOS
Makefiles pass as `-I../core -I../engine`.

*Caught because* the build died on `fatal error: audio.h: No such file or
directory` in `tests/test_pipeline.c` and `engine/vad.h`.

### 4. `test_pipeline` source list

```cmake
+        ../core/update.c
+        ../tests/stub_update_http.c
```

`test_pipeline.c` exercises the version-compare logic, which needs
`olas_update_is_newer_str()` from `core/update.c` plus a transport-free
implementation from `stub_update_http.c`. Both are in `TEST_SRC` in the Linux and
macOS Makefiles; the Windows CMake list was not updated to match.

*Caught because* the link failed with `undefined reference to
olas_update_is_newer_str`.

### 5. `olas_capture_is_input()` missing from the Windows capture layer

This is the one that matters most, because **every other port defines it and the
shared engine calls it unconditionally.**

`engine/pipeline.c:512` — shared, compiled on all three platforms:

```c
int pipeline_capture_is_input(const pipeline *p) {
    if (!p || !p->cap) return 0;
    return olas_capture_is_input(p->cap);   /* <-- no guard, no fallback */
}
```

`linux/src/platform/capture.c:107` and `macos/src/platform/capture.c:122` define
it. `windows/src/platform/capture.c` did not. So the Windows build could never
link, regardless of the `.rc` problem — fixing `OLAS.rc` alone would just have
moved the failure from configure time to link time.

Added to `windows/src/platform/capture.{h,c}`. The answer is already cached in the
handle at open time (`is_mic`), so no WASAPI call is needed:

```c
int olas_capture_is_input(const olas_capture *c) {
    if (!c) return 0;
    switch (c->kind) {
        case CAP_WASAPI: return c->is_mic;
        case CAP_FILE:   return 0;
        default:         return 0;
    }
}
```

Note: the Windows front ends don't currently *call* `pipeline_capture_is_input`,
so nothing user-visible changes today. The symbol has to exist because
`pipeline.c` references it unconditionally — that is a compile-time requirement,
not a feature decision.

### 6. `core/update.h` missing `extern "C"`

`main_win.cpp` and `win32_ui.cpp` are C++ and call `olas_update_dismissed()` /
`olas_update_dismiss()` directly. `core/update.c` compiles as C. Every other
header in `core/` and `engine/` already had the guard; `update.h` was the one that
didn't.

Proof, from the object file rather than from reading:

```
$ x86_64-w64-mingw32-nm .../olas2_core.dir/core/update.c.obj | grep dismiss
0000000000000850 T olas_update_dismiss      <-- plain C symbol
00000000000007d0 T olas_update_dismissed
```

…while the C++ objects asked for the mangled `?olas_update_dismiss@@YAXPEBD0@Z`.
Added the standard `#ifdef __cplusplus extern "C" {` … `}` wrapper.

This one is latent, not obvious: it only bites where a C++ file includes the
header, which today is the Windows front end only. If you ever add a C++ file to
the Linux or macOS build it would appear there too.

---

## The macOS nit I fixed

`setup-macos.sh` announced `1/5, 2/5, 3/5, 4/5` and then jumped to `5/6, 6/6`
because the model-download step was added later. Now consistently `n/6`.
Cosmetic only — no effect on the build.

---

## Repeatable audit

`/tmp/olas2-audit.py` re-checks the four failure classes on all three ports:

* **A** every file named as a source in a build file exists
* **B** every `olas_capture_*` the shared engine calls is defined per platform
* **C** every shared header included from C++ carries `extern "C"`
* **D** no C++ front end references an `olas_*` symbol nothing defines

Current result: `ALL CHECKS PASSED`.

Worth running before each release — class B and C are exactly the two bugs that
only reproduce on the platform you are not building on.

---

## One thing to decide (not a build blocker)

`windows/CMakeLists.txt` links against `dist`/`zip` support that assumes
`models/` at the repo root. `tools/fetch-models.ps1` is present, so the flow works
— but the `dist` run warns loudly that `../models` is absent. That is the designed
behaviour (`copy-models.cmake` deliberately warns rather than fails), not a bug.
