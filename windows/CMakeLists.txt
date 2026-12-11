cmake_minimum_required(VERSION 3.20)

# RC must be declared HERE, not enabled later.
#
# target_sources(olas2 PRIVATE src/OLAS.rc) is silently ignored by MSVC when
# the RC language is not enabled: no error, no warning, and no "Building RC
# object" line in the build output. The exe then links with an empty resource
# section, which means no application icon, no version information and - the
# reason this matters - no embedded manifest.
#
# That last one is what was producing the failure the .rc file was supposed to
# prevent. A WIN32 GUI executable without a manifest gets the compatibility
# shim's default behaviour and, more importantly, no dependency on the Common
# Controls 6.0 assembly, so the loader resolves imports against the legacy
# control set. The symptom is a load-time dialog naming the EXE rather than the
# DLL: "The ordinal NNN could not be located in the dynamic link library
# ...olas2.exe".
#
# Enabling RC only under `if(NOT MSVC)` (the previous arrangement) was exactly
# backwards: MSVC is the toolchain that needs rc.exe here.
project(OLAS2 VERSION 2.0.1 LANGUAGES C CXX RC)

# ---------------------------------------------------------------------------
# OLAS 2 for Windows — real-time local speech-to-text, Parakeet TDT 0.6B v3.
#
# This is the Windows port of the Olas2 codebase (Olas-hetero/olas2, the
# Parakeet successor to Olas-Linux 1.1) and it carries the whole Windows layer
# forward from Olas-Win 1.6 — the WASAPI loopback capture, the Win32 window, the
# update check and the release tooling. What changed is the engine.
#
# Structure, and why it is this way:
#
#   src/core/      portable: ring, config, language table, thread plan, sinks,
#                  text writer. No Windows API, no inference.
#   src/engine/    portable: engine interface, Parakeet backend, VAD segmenter,
#                  and the pipeline that joins capture -> VAD -> engine -> sink.
#   src/platform/  the ONLY Windows-dependent directory: WASAPI capture, WAV
#                  file capture, capture dispatch, the hardware probe.
#   src/app/       main_win.cpp — CLI, wiring, the worker thread.
#   src/ui/        win32_ui.cpp — one pane, the toolbar and the Options menu.
#
# Splitting it this way is what makes the port auditable: every line that could
# differ between the two platforms is in src/platform, and the parts that decide
# what appears on screen (segmentation, decoding, normalisation) are literally
# the same source files as the Linux build. `ctest` runs those portable parts
# with no model and no sound card.
#
# Inference comes from whisper.cpp, which also provides parakeet.cpp, the ggml
# backends and Silero VAD. The Windows whisper.cpp tree already exists at
#     ../../whisperpipe/windowswhisperpipe/whisper.cpp
# and is what libparakeet is built from. Override with -DWHISPER_DIR=<path>.
# ---------------------------------------------------------------------------

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(MSVC)
    add_compile_options(/experimental:c11atomics)
endif()

# ---------------------------------------------------------------------------
# Link the C/C++ runtime STATICALLY under MSVC (/MT instead of /MD).
# ---------------------------------------------------------------------------
# Without this, CMake defaults to MultiThreadedDLL (/MD), and the resulting
# olas2.exe imports vcruntime140.dll and msvcp140.dll. Those are the Visual C++
# Redistributable: present on a dev machine (the Build Tools install them), not
# present on a clean Windows box. Running the exe there fails at load time with
#     "The ordinal 345 could not be located in the dynamic link library ...
#      olas2.exe"
# which is a *version mismatch* wording, not a missing-file one — the system
# finds an older vcruntime140.dll elsewhere (System32, another app's private
# copy) and it does not export the ordinal this binary needs. Confusing, and it
# names the exe rather than the DLL it could not satisfy.
#
# Static runtime makes the exe self-contained: no redistributable to install, no
# DLL-order roulette, and the zip is genuinely portable. This is the same goal
# the MinGW branch already had with -static-libgcc -static-libstdc++ below —
# the MSVC side simply never got the equivalent, so only MinGW builds were
# self-contained and only MSVC builds broke on a clean machine.
#
# Must be set before the first target is created, hence its position here.
# CMake 3.15+ honours this; the project already requires 3.20.
if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    message(FATAL_ERROR
        "Debug builds are ~5x slower and the pipeline is real-time. "
        "Reconfigure with -DCMAKE_BUILD_TYPE=Release")
endif()

# ---------------------------------------------------------------------------
# whisper.cpp tree (parakeet + ggml + Silero VAD)
# ---------------------------------------------------------------------------
# Resolved relative to this source dir by default, so the same checkout layout
# the Linux build uses works here:
#
#   olas2-win/
#     tools/whisper.cpp     <- vendored by -DOLAS2_FETCH_DEPS=ON or fetch-deps.ps1
#
# `tools/whisper.cpp` is the supported location and mirrors olas2-linux, which
# clones there via `make whisper-deps`. The old default pointed into the
# sibling whisperpipe repo; that tree has since been removed, so the vendored
# path is now the only one that works without an explicit -DWHISPER_DIR.
#
# Two ways to populate it:
#   cmake -B build -DOLAS2_FETCH_DEPS=ON      # clones at configure time
#   powershell -File tools/fetch-deps.ps1     # clones, then configure normally
#
# The commit is pinned to the one this project was developed against, because
# parakeet.cpp's tensor layout and the quantizer's block handling are tied to
# the model format: a newer whisper.cpp may not load the shipped GGUF.

set(OLAS2_WHISPER_PIN "307869af285d7f6f689ba100b3515e2d1b3feb05"
    CACHE STRING "whisper.cpp commit to vendor")
set(OLAS2_WHISPER_REPO "https://github.com/ggml-org/whisper.cpp.git"
    CACHE STRING "whisper.cpp git URL")
option(OLAS2_FETCH_DEPS
    "Clone whisper.cpp into tools/ at configure time if it is missing" OFF)

set(_vendored "${CMAKE_CURRENT_SOURCE_DIR}/../tools/whisper.cpp")

# Fetch before probing, so a first configure with -DOLAS2_FETCH_DEPS=ON works
# in one command rather than requiring a second run.
if(OLAS2_FETCH_DEPS AND NOT EXISTS "${_vendored}/src/parakeet.cpp")
    find_package(Git REQUIRED)
    message(STATUS "OLAS2: vendoring whisper.cpp -> ${_vendored}")
    execute_process(
        COMMAND ${GIT_EXECUTABLE} clone --quiet "${OLAS2_WHISPER_REPO}" "${_vendored}"
        RESULT_VARIABLE _clone_rc)
    if(NOT _clone_rc EQUAL 0)
        message(FATAL_ERROR "git clone of whisper.cpp failed (${_clone_rc})")
    endif()
    execute_process(
        COMMAND ${GIT_EXECUTABLE} -C "${_vendored}" checkout --quiet "${OLAS2_WHISPER_PIN}"
        RESULT_VARIABLE _co_rc)
    if(NOT _co_rc EQUAL 0)
        message(FATAL_ERROR "checkout of ${OLAS2_WHISPER_PIN} failed (${_co_rc})")
    endif()
endif()

set(_whisper_candidates
    "${_vendored}"
    # Legacy layout, kept last so an existing checkout still wins over nothing
    # but never over the vendored tree.
    "${CMAKE_CURRENT_SOURCE_DIR}/../whisperpipe/windowswhisperpipe/whisper.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../whisperpipe/windowswhisperpipe"
)
set(WHISPER_DIR "" CACHE PATH "Path to the whisper.cpp tree (contains src/parakeet.cpp)")

if(NOT WHISPER_DIR)
    foreach(_c IN LISTS _whisper_candidates)
        if(EXISTS "${_c}/src/parakeet.cpp")
            set(WHISPER_DIR "${_c}")
            break()
        endif()
    endforeach()
endif()

if(NOT WHISPER_DIR OR NOT EXISTS "${WHISPER_DIR}/src/parakeet.cpp")
    message(FATAL_ERROR
        "Could not find the whisper.cpp tree.\n"
        "Looked for src/parakeet.cpp in:\n"
        "  ${_whisper_candidates}\n"
        "\n"
        "Vendor it (recommended):\n"
        "  cmake -B build -DOLAS2_FETCH_DEPS=ON\n"
        "or\n"
        "  powershell -ExecutionPolicy Bypass -File tools/fetch-deps.ps1\n"
        "or point at an existing checkout:\n"
        "  -DWHISPER_DIR=C:/path/to/whisper.cpp")
endif()

# Warn if the checkout is not the pinned commit: a different revision may not
# load the shipped model, and that failure looks like a corrupt file.
if(EXISTS "${WHISPER_DIR}/.git")
    execute_process(
        COMMAND git -C "${WHISPER_DIR}" rev-parse HEAD
        OUTPUT_VARIABLE _whisper_head OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET)
    if(_whisper_head AND NOT _whisper_head STREQUAL OLAS2_WHISPER_PIN)
        message(WARNING
            "whisper.cpp is at ${_whisper_head}, expected ${OLAS2_WHISPER_PIN}.\n"
            "The shipped Parakeet model may fail to load. Run tools/fetch-deps.ps1\n"
            "to pin it, or ignore this if you know what you are doing.")
    endif()
endif()

message(STATUS "OLAS2: whisper.cpp tree: ${WHISPER_DIR}")

# ---------------------------------------------------------------------------
# OpenMP, statically
# ---------------------------------------------------------------------------
# ggml is built with GGML_OPENMP=ON and calls GOMP_*. CMake would resolve
# OpenMP::OpenMP_CXX to the DYNAMIC libgomp.dll.a import library by default,
# which beats the toolchain's -static (an explicit import lib wins) and drags
# libgomp-1.dll next to the exe. Pin the static archive instead. Same fix, same
# reason, as windowswhisperpipe's CMakeLists.
if(NOT MSVC)
    execute_process(
        COMMAND "${CMAKE_CXX_COMPILER}" -fopenmp -print-file-name=libgomp.a
        OUTPUT_VARIABLE _MINGW_LIBGOMP_STATIC OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(_MINGW_LIBGOMP_STATIC MATCHES "^libgomp\\.a$")
        message(FATAL_ERROR "static libgomp.a not found for ${CMAKE_CXX_COMPILER}")
    endif()
    set(OpenMP_CXX_LIB_NAMES "gomp" CACHE STRING "" FORCE)
    set(OpenMP_C_LIB_NAMES   "gomp" CACHE STRING "" FORCE)
    set(OpenMP_gomp_LIBRARY  "${_MINGW_LIBGOMP_STATIC}" CACHE FILEPATH "" FORCE)
endif()

# ---------------------------------------------------------------------------
# MSVC: turn OpenMP OFF, because it would undo the static runtime above.
# ---------------------------------------------------------------------------
# ggml defaults GGML_OPENMP to ON and, when enabled, does
#     target_link_libraries(ggml-cpu PRIVATE OpenMP::OpenMP_CXX)
# (ggml/src/ggml-cpu/CMakeLists.txt:78-79). Under MSVC that target resolves to
# /openmp, whose runtime is vcomp140.dll — a member of the Visual C++
# Redistributable. So leaving OpenMP on reintroduces exactly the dependency the
# CMAKE_MSVC_RUNTIME_LIBRARY=/MT block at the top of this file removed, but in a
# subtler form: olas2.exe would import vcomp140.dll instead of vcruntime140.dll
# and fail on a clean machine the same way ("ordinal not found"), only now the
# offender is not the runtime everyone remembers to install.
#
# Turning it off costs nothing here. ggml-cpu parallelises through its own
# thread pool (ggml-cpu has GGML_USE_OPENMP-gated code and a non-OpenMP path;
# whisper.cpp spawns its own std::threads for decoding). The Linux build keeps
# OpenMP because libgomp.a is linked statically there, which is a different
# situation — that path is already handled above and is untouched by this.
#
# Set before add_subdirectory(WHISPER_DIR) below, or the option is already
# cached by the time we ask.
if(MSVC)
    set(GGML_OPENMP OFF CACHE BOOL "" FORCE)
endif()

# ---------------------------------------------------------------------------
# What to build
# ---------------------------------------------------------------------------
# CPU only. This is not a limitation that has not been got round; it is the
# design (see src/core/plan.h): Parakeet runs at RTF ~0.10-0.15 on four cores, so
# an accelerator cannot produce a perceptible improvement, and the whole GPU
# path — a second backend, a second build, vendor drivers — buys nothing.
option(BUILD_CLI   "Build olas2c.exe, the console front end"   ON)
option(BUILD_GUI   "Build olas2.exe, the window"               ON)
option(BUILD_TESTS "Build the model-free unit tests"           ON)

# The portable half lives in ../core and ../engine — ONE copy shared with the
# macOS and Linux builds. Only src/platform, src/app and src/ui are Windows.
set(OLAS2_CORE_SRC
    ../core/util.c
    ../core/audio.c
    ../core/lang.c
    ../core/config.c
    ../core/probe.c
    ../core/plan.c
    ../core/sink.c
    ../core/writer.c
    ../core/update.c
)

set(OLAS2_ENGINE_SRC
    ../engine/engine.c
    ../engine/engine_parakeet.c
    ../engine/engine_whisper.c
    ../engine/pipeline.c
    ../engine/vad.c
)



set(OLAS2_PLATFORM_SRC
    src/platform/capture.c
    src/platform/capture_wasapi.c
    src/platform/capture_file.c
    src/platform/probe_win.c
    src/platform/update_http_win.c
)

# Shared by both front ends. A static library rather than a list of sources,
# because the CLI and the window must run the SAME pipeline — that is the whole
# reason src/engine/pipeline.c exists. Linking both against one archive makes
# that structural instead of a convention.
add_library(olas2_core STATIC
    ${OLAS2_CORE_SRC}
    ${OLAS2_ENGINE_SRC}
    ${OLAS2_PLATFORM_SRC}
)

# miniaudio: a single-header library, compiled exactly once. It has to be C
# (not C++), because the header uses C-only constructs under _Atomic and the
# converter path. One translation unit, everything else includes the header.
add_library(olas2_miniaudio STATIC src/platform/miniaudio_impl.c)
target_include_directories(olas2_miniaudio PUBLIC src/platform)

# --- whisper.cpp: build parakeet, whisper (the Silero VAD API lives there) and
# ggml as static libraries, nothing else.
#
# WHISPER_BUILD_EXAMPLES off keeps parakeet-cli, the quantizer and the server
# out of the build; WHISPER_BUILD_TESTS off keeps the ggml test suite out. Both
# are 90% of that tree's build time.
set(BUILD_SHARED_LIBS      OFF CACHE BOOL "" FORCE)
set(GGML_NATIVE            ON  CACHE BOOL "" FORCE)
set(GGML_CPU               ON  CACHE BOOL "" FORCE)
set(GGML_CUDA              OFF CACHE BOOL "" FORCE)
set(GGML_VULKAN            OFF CACHE BOOL "" FORCE)
set(GGML_HIP               OFF CACHE BOOL "" FORCE)
set(GGML_METAL             OFF CACHE BOOL "" FORCE)
set(WHISPER_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(WHISPER_BUILD_TESTS    OFF CACHE BOOL "" FORCE)
set(WHISPER_BUILD_SERVER   OFF CACHE BOOL "" FORCE)
# Silero VAD is part of libwhisper; the pipeline calls whisper_vad_* directly.
add_subdirectory(${WHISPER_DIR} ${CMAKE_BINARY_DIR}/whisper.cpp EXCLUDE_FROM_ALL)

target_include_directories(olas2_core PUBLIC
    ..
    ../core
    ../engine
    src
    src/platform
    src/app
    src/ui
    ${WHISPER_DIR}/include
    # ggml-backend.h is not re-exported by the whisper/parakeet targets; the
    # probe uses it to list devices, and parakeet.h includes ggml-cpu.h.
    ${WHISPER_DIR}/ggml/include
)

target_compile_definitions(olas2_core PUBLIC
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _CRT_SECURE_NO_WARNINGS
    OLAS2_WITH_WHISPER=1
    OLAS2_WITH_PULSE=0      # the Linux switch; 0 tells capture.h there is no
                            # PulseAudio branch compiled in
)

# Static archives: consumers first, providers after. parakeet and whisper are
# independent (neither calls the other), but both pull in ggml.
target_link_libraries(olas2_core PUBLIC
    parakeet
    whisper
    ggml
    ggml-cpu
    ggml-base
    olas2_miniaudio
)

# System libraries:
#   ole32/oleaut32/uuid — WASAPI COM inside miniaudio
#   comctl32            — the window's common controls
#   davapi/avrt         — dark title bar, MMCSS for the capture thread
#   winhttp             — the update check
target_link_libraries(olas2_core PUBLIC
    ole32 oleaut32 uuid comctl32 dwmapi avrt winhttp user32 gdi32 advapi32 shell32
    # uxtheme: SetWindowTheme(). Without it the dark-menu call in win32_ui.cpp
    # links against nothing and fails with an unresolved external.
    uxtheme
)

if(NOT MSVC)
    target_compile_options(olas2_core PRIVATE -fopenmp)
    target_link_libraries(olas2_core PUBLIC stdc++ gomp)
endif()

# ---------------------------------------------------------------------------
# Version stamps (used by the window title and the update check)
# ---------------------------------------------------------------------------
include(GNUInstallDirs)

set(GIT_FOUND FALSE)
find_package(Git QUIET)
if(GIT_FOUND AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/.git")
    execute_process(
        COMMAND ${GIT_EXECUTABLE} rev-parse --short HEAD
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        OUTPUT_VARIABLE OLAS2_GIT_SHA
        OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    execute_process(
        COMMAND ${GIT_EXECUTABLE} rev-parse --abbrev-ref HEAD
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        OUTPUT_VARIABLE OLAS2_GIT_BRANCH
        OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
endif()
if(NOT OLAS2_GIT_SHA)
    set(OLAS2_GIT_SHA "unknown")
endif()
if(NOT OLAS2_GIT_BRANCH)
    set(OLAS2_GIT_BRANCH "unknown")
endif()

string(TIMESTAMP OLAS2_BUILD_DATE "%Y-%m-%d %H:%M:%S UTC" UTC)

# GitHub repo whose releases are checked for updates. "owner/name"; empty
# disables the check. This is the same repo Olas-Win 1.6 used.
set(OLAS2_UPDATE_REPO "Igna-Mendez/Open-Local-Audio-Scribe-OLAS" CACHE STRING
    "GitHub repo (owner/name) for update checks; empty to disable")

set(OLAS2_DEFS
    OLAS2_GIT_SHA="${OLAS2_GIT_SHA}"
    OLAS2_GIT_BRANCH="${OLAS2_GIT_BRANCH}"
    OLAS2_BUILD_DATE="${OLAS2_BUILD_DATE}"
    OLAS2_UPDATE_REPO="${OLAS2_UPDATE_REPO}"
    OLAS2_VERSION="${PROJECT_VERSION}"
)

# ---------------------------------------------------------------------------
# The window
# ---------------------------------------------------------------------------
if(BUILD_GUI)
    add_executable(olas2 WIN32
        src/app/main_win.cpp
        src/ui/win32_ui.cpp
        src/ui/update_check.cpp
    )
    target_compile_definitions(olas2 PRIVATE ${OLAS2_DEFS})
    target_link_libraries(olas2 PRIVATE olas2_core)

    if(WIN32)
        target_sources(olas2 PRIVATE src/OLAS.rc)
        # CMAKE_CURRENT_SOURCE_DIR, not CMAKE_SOURCE_DIR: this tree is a
        # subdirectory of the unified repo, so the latter points at whichever
        # directory cmake was invoked from and the .rc's include path would be
        # wrong under any other entry point.
        set_property(SOURCE src/OLAS.rc PROPERTY INCLUDE_DIRECTORIES
            "${CMAKE_CURRENT_SOURCE_DIR};${CMAKE_CURRENT_SOURCE_DIR}/src")
        if(MINGW)
            set(CMAKE_RC_COMPILER_INIT windres)
        endif()
        # Under MSVC, RC is already enabled by project(... RC) above and
        # rc.exe is found automatically - no enable_language call needed.
    endif()

    if(MSVC)
        # WIN32 sets /SUBSYSTEM:WINDOWS, whose CRT entry is WinMainCRTStartup;
        # this program uses int main() + CommandLineToArgvW.
        # /MANIFESTINPUT merges our manifest fragment into the SINGLE manifest
        # the linker already emits (vs_link_exe passes /MANIFEST:EMBED,ID=1).
        # That is why this works and the .rc route does not: /MANIFESTINPUT
        # adds to the manifest being built, whereas `1 RT_MANIFEST` in the .rc
        # supplies a second one and cvtres rejects the duplicate with
        #   CVT1100: duplicate resource. type:MANIFEST, name:1
        #
        # Unlike VS_GLOBAL_ApplicationManifest this is a plain linker flag, so
        # it applies to Ninja and the Visual Studio generators alike. It is
        # also the whole reason the GUI runs at all: without the Common
        # Controls 6.0 dependency in here, TaskDialogIndirect cannot be
        # resolved and the process dies before main() with
        # "The ordinal NNN could not be located in the dynamic link library
        # ...olas2.exe".
        #
        # Doubling the quotes keeps CMake from escaping the backslashes into
        # the path. Forward slashes would also work but paths here are native.
        set_target_properties(olas2 PROPERTIES LINK_FLAGS
            "/ENTRY:mainCRTStartup /MANIFESTINPUT:\"${CMAKE_CURRENT_SOURCE_DIR}/src/OLAS.manifest\"")
        target_compile_options(olas2 PRIVATE /utf-8 /O2 /arch:AVX2 /fp:fast)

    endif()

    if(MINGW)
        target_link_options(olas2 PRIVATE
            -static -static-libgcc -static-libstdc++ -mwindows)
    endif()
endif()

# ---------------------------------------------------------------------------
# The console front end
# ---------------------------------------------------------------------------
# Same pipeline, no window. This is what --diagnose, --write-config, --wav and
# --list-devices are usable from, and it is the only way to run the program on
# a machine with no working desktop session.
if(BUILD_CLI)
    add_executable(olas2c src/app/main_cli.c)
    target_compile_definitions(olas2c PRIVATE ${OLAS2_DEFS})
    target_link_libraries(olas2c PRIVATE olas2_core)
    if(MINGW)
        target_link_options(olas2c PRIVATE -static -static-libgcc -static-libstdc++)
    endif()
endif()

# ---------------------------------------------------------------------------
# Tests: the portable half, with no model, no GPU and no sound card.
#
# These are the same files the Linux build tests. Keeping them identical means a
# segmentation bug found on Linux is caught here without a Windows machine in
# the loop, which is the only way a port this size stays honest.
# ---------------------------------------------------------------------------
if(BUILD_TESTS)
    enable_testing()
    # Keep this list identical to TEST_SRC in linux/Makefile and
    # macos/Makefile. They differ on purpose only in the platform layer; the
    # test set is the same three-way, which is what makes a Linux test run
    # meaningful evidence for the Windows build.
    #
    # ../core/update.c + ../tests/stub_update_http.c were missing here: the
    # version-compare cases in test_pipeline.c call olas_update_is_newer_str(),
    # which update.c defines and stub_update_http.c gives a transport-free
    # body. Without them the test target failed at link time under MSVC with
    # LNK2019 rather than at configure time, so it looked like a test bug.
    add_executable(test_pipeline
        ../tests/test_pipeline.c
        ../core/audio.c
        ../engine/vad.c
        ../core/update.c
        ../core/writer.c
        ../core/lang.c
        ../core/util.c
        ../core/config.c
        ../core/plan.c
        ../tests/stub_probe.c
        ../tests/stub_update_http.c
    )
    # The shared half moved to ../core and ../engine when the three ports were
    # unified, so src/core and src/engine no longer exist here. These are the
    # same two directories the Linux and macOS Makefiles pass (-I../core
    # -I../engine); they are the ones that resolve audio.h and vad.h.
    target_include_directories(test_pipeline PRIVATE ../core ../engine)
    # No "m": on MSVC the maths functions live in the CRT's ucrt.lib, which is
    # linked automatically. "Open input file 'm.lib'" is what happens if you
    # carry a Unix link line over unchanged.
    if(NOT MSVC)
        target_link_libraries(test_pipeline PRIVATE m)
    endif()
    add_test(NAME pipeline COMMAND test_pipeline)
endif()

# ---------------------------------------------------------------------------
# dist: a folder with everything needed to run, and zip: that folder zipped.
# ---------------------------------------------------------------------------
set(DIST_DIR "${CMAKE_BINARY_DIR}/dist/OLAS2-win64")
set(DIST_ZIP "${CMAKE_BINARY_DIR}/dist/OLAS2-win64-${PROJECT_VERSION}.zip")

# Everything below is relative to THIS file, not to the repository root.
# When this tree was its own repo, CMAKE_SOURCE_DIR and this directory were the
# same thing, so the two were interchangeable. In the unified repo the Windows
# build is a subdirectory and CMake is run from windows/, which makes
# CMAKE_SOURCE_DIR the directory the user happened to configure from. These are
# all files that live next to this CMakeLists.txt (OLAS2.bat, olas2.conf,
# OLAS.ico, cmake/copy-models.cmake), so CMAKE_CURRENT_SOURCE_DIR is the one that
# is correct in both layouts.
#
# README.md, LICENSE and CHANGELOG.md are the exception: they
# live once at the repository root now, and the Windows-specific release notes
# are docs/WINDOWS.md. They are copied only when they exist, so `dist` works
# whether or not a release has written the notes yet.
add_custom_target(dist
    # Start from empty. copy_if_different never deletes, so re-running dist over
    # an existing folder kept files that a previous layout shipped -- notably
    # fetch-models.ps1 at the root after it moved into tools\. The packaged
    # folder then had two copies of the script and the root one, being
    # location-aware, wrote its models one level ABOVE the package. Wiping the
    # target first makes the contents of the zip a function of this CMakeLists
    # alone, which is the only way "what ships" stays auditable.
    COMMAND ${CMAKE_COMMAND} -E rm -rf "${DIST_DIR}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${DIST_DIR}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:olas2>" "${DIST_DIR}/olas2.exe"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:olas2c>" "${DIST_DIR}/olas2c.exe"
    COMMAND ${CMAKE_COMMAND}
            -DMODELS_SRC=${CMAKE_CURRENT_SOURCE_DIR}/../models
            -DDIST_DIR=${DIST_DIR}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/copy-models.cmake
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/OLAS2.bat"   "${DIST_DIR}/OLAS2.bat"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/olas2.conf"  "${DIST_DIR}/olas2.conf"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/OLAS.ico"    "${DIST_DIR}/OLAS.ico"
    # fetch-models.ps1 goes into tools\, not the package root.
    #
    # OLAS2.bat tells the user to run
    #     powershell -ExecutionPolicy Bypass -File tools\fetch-models.ps1
    # and then invokes exactly that path itself when the model is missing. The
    # file used to be copied to the root, so that command did not exist and the
    # automatic path in the .bat failed too. The script is also location-aware
    # (see its header): sat in tools\ it writes to the parent, which here is the
    # package root -- the folder that holds olas2.exe, which is where the exe
    # looks for models\.
    COMMAND ${CMAKE_COMMAND} -E make_directory "${DIST_DIR}/tools"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/../tools/fetch-models.ps1" "${DIST_DIR}/tools/fetch-models.ps1"
    # README-WINDOWS.md, not the repository README: the release package ships
    # the guide for the OS it is for, not the developer front page.
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/../README-WINDOWS.md" "${DIST_DIR}/README.md"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/../LICENSE"     "${DIST_DIR}/LICENSE"
    # CHANGELOG.md lives once at the repository root. There used to be a
    # windows/CHANGELOG.md AND a windows/PATCHNOTES-2.0.md (itself a copy of an
    # older README) - two sources of truth for one release history.
    COMMAND ${CMAKE_COMMAND}
            -DOPTIONAL_FILE=${CMAKE_CURRENT_SOURCE_DIR}/../CHANGELOG.md
            -DDIST_DIR=${DIST_DIR} -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/copy-optional.cmake
    # docs/WINDOWS.md is NOT shipped. It is the build-and-test guide for people
    # compiling from source; an end user who unpacked the zip has no use for
    # cmake flags and RC-language notes. README-WINDOWS.md above is the guide
    # for this package.
    DEPENDS olas2 olas2c
    COMMENT "Packaging OLAS2-win64 into ${DIST_DIR}"
    VERBATIM
)

add_custom_target(zip
    COMMAND ${CMAKE_COMMAND} -E rm -f "${DIST_ZIP}"
    COMMAND ${CMAKE_COMMAND} -E tar cfv "${DIST_ZIP}" --format=zip -- "${DIST_DIR}"
    DEPENDS dist
    COMMENT "Zipping ${DIST_ZIP}"
    VERBATIM
)
