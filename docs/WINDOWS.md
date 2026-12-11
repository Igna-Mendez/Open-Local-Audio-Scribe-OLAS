# Building and testing OLAS on Windows

For **installing** a release, see [README-WINDOWS.md](../README-WINDOWS.md).
This page is for working on the source.

---

## Dependencies

- **CMake** 3.20 or newer — <https://cmake.org/download/>
- **Git** — <https://git-scm.com/download/win>
- A C/C++ toolchain, either:
  - **MinGW-w64** (GCC for Windows), or
  - **Visual Studio 2019/2022/2026** with "Desktop development with C++"

MinGW-w64 is the simpler path. With MSVC, run the commands from a **Developer
PowerShell for VS** so the compiler is on `PATH`.

---

## Build

```powershell
cd windows
cmake -B build -DOLAS2_FETCH_DEPS=ON
cmake --build build --config Release
```

`-DOLAS2_FETCH_DEPS=ON` clones and pins whisper.cpp into `tools\whisper.cpp` at
configure time, so one command does everything. Omit it if you have already run
`tools\fetch-deps.ps1`.

Produces:

```
build\olas2.exe     the window
build\olas2c.exe    the console version
```

### Packaging

```powershell
cmake --build build --target zip
```

→ `build\dist\OLAS2-win64-<version>.zip`, containing both exes, the config, the
icon, the launcher, `tools\fetch-models.ps1` and the docs. It does **not** bundle
models — put them in `..\models` first if you want them included.

### Why the RC language matters

`project(OLAS2 ... LANGUAGES C CXX RC)` is not incidental. `target_sources(... OLAS.rc)`
is **silently ignored** by MSVC when RC is not enabled — no error, no warning, no
`Building RC object` line — and the exe then links with an empty resource section.

The consequence is a load-time failure, not a cosmetic one: `olas2.exe` imports
from `COMCTL32.dll`, and `TaskDialogIndirect` exists only in the v6 assembly,
which a Win32 exe activates *only* through a manifest. Without one, Windows binds
the legacy v5 and the process dies before `main()` with
*"The ordinal NNN could not be located in the dynamic link library …olas2.exe"*.

The manifest is supplied with `/MANIFESTINPUT`, which merges into the single
manifest the linker emits. A `1 RT_MANIFEST` in the `.rc` collides with
`vs_link_exe` and fails with `CVT1100: duplicate resource`.

---

## Test

### 1. Unit tests (seconds)

```powershell
ctest --test-dir build --output-on-failure -C Release
```

Expect `180 checks, 0 failure(s)`. The same suite runs on Linux and macOS.

### 2. Transcribe a file (seconds, needs the model)

```powershell
build\olas2c.exe --wav tools\whisper.cpp\samples\jfk.wav
```

Expect a header naming the model, then three or four `[eng]` lines beginning
`And so, my fellow Americans.`

Then the same file on the energy gate, which is the shipped default:

```powershell
build\olas2c.exe --wav tools\whisper.cpp\samples\jfk.wav --vad-model -
```

Both must produce text. If only one does, the fault is in the VAD path.

### 3. Diagnostics

```powershell
build\olas2c.exe --diagnose
```

`--diagnose` does not load the model, so it cannot report whether the GGUF is
present — that comes from a normal run, as a `model` line.

### 4. The window

```powershell
build\olas2.exe
```

With no model present it must open and show the reason as its first line rather
than exiting. If it does not launch at all, that is almost always the manifest
problem above — check the build log contains `Building RC object`.

---

## Troubleshooting

| Symptom | Fix |
| --- | --- |
| `Could not find the whisper.cpp tree` | Add `-DOLAS2_FETCH_DEPS=ON`, or run `tools\fetch-deps.ps1` |
| No `Building RC object` in the build log | RC language not enabled — confirm `LANGUAGES C CXX RC` in `project()` |
| `CVT1100: duplicate resource. type:MANIFEST` | The `.rc` is supplying a manifest as well as `/MANIFESTINPUT`; remove it from the `.rc` |
| `The ordinal NNN … olas2.exe` at launch | No Common Controls dependency in the manifest; run `mt.exe -inputresource:build\olas2.exe;#1 -out:m.xml` and check for `Microsoft.Windows.Common-Controls` |
| `could not load Parakeet model` | `.\tools\fetch-models.ps1` |
| `Open input file 'm.lib'` | A Unix link line was carried over; the maths library is in the CRT on MSVC |
| `unresolved external … olas_update_dismiss` | A shared header lost its `extern "C"` guard; the C++ front end is asking for a mangled name |

---

## What to send if something fails

```powershell
cd windows
build\olas2c.exe --diagnose > diag.txt 2>&1
build\olas2c.exe --wav tools\whisper.cpp\samples\jfk.wav --verbose >> diag.txt 2>&1
ctest --test-dir build --output-on-failure -C Release >> diag.txt 2>&1
cmake --version >> diag.txt; cl 2>&1 | Select-Object -First 1 >> diag.txt
dumpbin /dependents build\olas2.exe >> diag.txt
```
