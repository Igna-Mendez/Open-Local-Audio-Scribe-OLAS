#!/bin/bash
# setup-macos.sh — one-command build for Olas 2 on macOS.
#
# Run this on the Mac:   ./setup-macos.sh
#
# It checks the tools, builds the bundled whisper.cpp (Parakeet + ggml + Silero
# VAD) NATIVELY for this Mac with Apple clang, then builds Olas itself. Nothing
# in this folder was pre-built; the Linux binaries were removed on purpose,
# because ELF objects cannot be linked on macOS.
#
# Homebrew GCC is deliberately NOT used and NOT required. ggml has an
# Objective-C Metal backend, and Homebrew's gcc@13 carries a vestigial cc1obj
# frontend that fails on blocks, @autoreleasepool, @available and __bridge.

set -u

cd "$(dirname "$0")" || exit 1

say()  { printf '\n\033[1m%s\033[0m\n' "$*"; }
# %b (not %s) so \n in the message actually breaks the line instead of printing
# a literal backslash-n.
fail() { printf '\n\033[31mERROR:\033[0m %b\n' "$*" >&2; exit 1; }

say "1/6  Checking for Homebrew"
if ! command -v brew >/dev/null 2>&1; then
    fail "Homebrew is not installed. Install it first:
  /bin/bash -c \"\$(curl -fsSL https://raw.githubusercontent.com/Homebrew/install/HEAD/install.sh)\"
then run this script again."
fi
echo "    ok: $(brew --version | head -1)"

say "2/6  Checking for the Xcode command line tools"
# Apple clang is delivered by the command line tools, not by Homebrew.
if ! xcode-select -p >/dev/null 2>&1; then
    fail "Xcode command line tools are missing. Install them first:\n  xcode-select --install\nthen run this script again."
fi
echo "    ok: $(xcode-select -p)"

say "3/6  Checking for cmake, pkg-config, gtk4 and Apple clang"
for t in cmake pkg-config; do
    command -v "$t" >/dev/null 2>&1 || { echo "    installing $t"; brew install "$t"; }
done
if ! pkg-config --exists gtk4 2>/dev/null; then
    say "     gtk4 not found - installing the window toolkit"
    brew install gtk4 || echo "    WARNING: gtk4 install failed; only the CLI will be built."
fi
pkg-config --exists gtk4 2>/dev/null && echo "    ok: gtk4 present" || echo "    note: gtk4 missing, CLI-only build"
# whisper.cpp MUST be compiled with Apple clang, never Homebrew GCC.
# Homebrew's gcc@13 ships a vestigial 'cc1obj' Objective-C frontend that rejects
# blocks, @autoreleasepool, @available and __bridge. ggml's Metal backend
# (ggml/src/ggml-metal/*.m) is real Objective-C, so GCC turns it into thousands
# of bogus errors. clang compiles all of it, and needs no OpenMP here anyway.
if ! xcode-select -p >/dev/null 2>&1; then
    fail "Xcode command line tools are missing. Install them first:\n  xcode-select --install"
fi
PLAIN_CLANG="$(command -v clang 2>/dev/null || true)"
PLAIN_CLANGXX="$(command -v clang++ 2>/dev/null || true)"
CLANG="${PLAIN_CLANG:-clang}"
CLANGXX="${PLAIN_CLANGXX:-clang++}"
[ -x "$CLANG" ] || fail "No clang found on PATH, and xcrun could not locate one."
# Prove the toolchain is usable BEFORE spending minutes on whisper.cpp.
#
# /Library/Developer/CommandLineTools/usr/bin/clang is Apple's legacy driver
# shim: run directly it has no SDK sysroot and cannot find <stdio.h>. That is
# why this test exists, and why it asks xcrun to resolve the path instead.
#
# Ask xcrun for the path it would actually use (that path has the sysroot baked
# in). Note the `|| true`: if xcrun fails the substitution is empty and the
# guard below reports it cleanly rather than dying under `set -u`.
probe_src="$(mktemp "${TMPDIR:-/tmp}/olas2-probe.XXXXXX")"
printf '#include <stdio.h>\nint main(void){return 0;}\n' > "$probe_src"

# Try each candidate IN ORDER and keep the first that can actually compile.
# We do not guess which one is correct: `xcrun --find` may hand back the legacy
# CommandLineTools shim, while `xcrun --sdk macosx --find` usually resolves
# inside the active toolchain. Testing beats assuming.
SDK_C="$(xcrun --sdk macosx --find clang 2>/dev/null || true)"
SDK_CXX="$(xcrun --sdk macosx --find clang++ 2>/dev/null || true)"

CLANG_OK=""
for cand in "$SDK_C" "$PLAIN_CLANG" /usr/bin/clang; do
    [ -n "$cand" ] || continue
    [ -x "$cand" ] || continue
    if "$cand" -x c -fsyntax-only "$probe_src" >/dev/null 2>&1; then
        CLANG_OK="$cand"
        break
    fi
done
rm -f "$probe_src"

if [ -z "$CLANG_OK" ]; then
    fail "No working Apple clang found: none of the candidates below could\ncompile a file containing <stdio.h>.\n  xcrun --sdk macosx --find clang : ${SDK_C:-<none>}\n  command -v clang                 : ${PLAIN_CLANG:-<none>}\n  /usr/bin/clang                   : $( [ -x /usr/bin/clang ] && echo present || echo 'not executable' )\n  xcode-select -p                  : $(xcode-select -p)\nThis normally means the command line tools are half-installed, or a\nlicense has not been accepted. Fix with:\n  sudo xcode-select --reset\n  sudo xcodebuild -license accept"
fi

CLANG="$CLANG_OK"
if [ -n "$SDK_CXX" ] && [ -x "$SDK_CXX" ]; then
    CLANGXX="$SDK_CXX"
else
    CLANGXX="$(dirname "$CLANG")/clang++"
fi
echo "    ok: clang = $CLANG (SDK headers found)"

say "4/6  Building whisper.cpp natively (Parakeet + ggml + Silero VAD)"
echo "     first build takes several minutes; it compiles a lot of C/C++/ObjC"
if [ ! -f ../tools/whisper.cpp/CMakeLists.txt ]; then
    fail "../tools/whisper.cpp is missing or incomplete."
fi
# A build tree configured for one compiler cannot be reused with another, and a
# half-built tree from a failed GCC attempt will otherwise be picked up again.
if [ -f ../tools/whisper.cpp/build/CMakeCache.txt ]; then
    if ! grep -q "^CMAKE_C_COMPILER:FILEPATH=$CLANG$" ../tools/whisper.cpp/build/CMakeCache.txt; then
        echo "    stale build tree (different compiler) - removing it"
        rm -rf ../tools/whisper.cpp/build
    fi
fi
cmake -S ../tools/whisper.cpp -B ../tools/whisper.cpp/build \
    -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_SHARED_LIBS=OFF \
    -DGGML_NATIVE=ON \
    -DGGML_METAL=ON \
    -DGGML_OPENMP=OFF \
    -DCMAKE_C_COMPILER="$CLANG" \
    -DCMAKE_CXX_COMPILER="$CLANGXX" \
    -DWHISPER_BUILD_EXAMPLES=OFF \
    -DWHISPER_BUILD_TESTS=OFF \
    -DWHISPER_BUILD_SERVER=OFF || fail "cmake configure failed"
cmake --build ../tools/whisper.cpp/build -j"$(sysctl -n hw.ncpu)" || fail "whisper.cpp build failed"
[ -f ../tools/whisper.cpp/build/src/libwhisper.a ] || fail "libwhisper.a was not produced"
echo "    ok: whisper.cpp built"

say "5/6  Building Olas 2"
make || fail "Olas build failed"

# The speech models are ~700 MB and deliberately not in the archive. Without
# them the binary launches but cannot transcribe anything, and the only clue is
# a single line on stderr. Fetch them here so a fresh setup ends in a working
# program rather than a window that hears nothing.
say "6/6  Downloading the speech models (~700 MB, one time)"
# Models live at the repository root, shared by all three platform builds,
# so this must agree with MODELS_DIR in the Makefile.
MODELS_DIR="$PWD/../models"
if [ -f "$MODELS_DIR/parakeet-tdt-0.6b-v3-q8_0.gguf" ]; then
    echo "    ok: Parakeet model already present"
else
    if [ -x ../tools/fetch-models.sh ]; then
        echo "     this can take several minutes on a slow connection"
        ../tools/fetch-models.sh || fail "model download failed.
Re-run just this step with:
  ../tools/fetch-models.sh"
    else
        fail "../tools/fetch-models.sh is missing or not executable."
    fi
fi

# Verify, because a silently short download is worse than a missing one.
for f in "$MODELS_DIR/parakeet-tdt-0.6b-v3-q8_0.gguf"; do
    if [ ! -f "$f" ]; then
        fail "Model not found after download: $f"
    fi
    sz=$(wc -c < "$f" | tr -d ' ')
    if [ "$sz" -lt 100000000 ]; then
        fail "Model looks truncated ($sz bytes). Delete it and re-run:
  rm -f '$f' && ../tools/fetch-models.sh"
    fi
    echo "    ok: $(basename "$f") ($((sz / 1024 / 1024)) MiB)"
done

say "DONE"
if [ -x ./olas2-gtk ]; then
    echo "  Window  : ./olas2-gtk"
fi
if [ -x ./olas2 ]; then
    echo "  Terminal: ./olas2"
fi
echo
echo "  ---- to actually hear anything ----"
echo
if [ -d "/Library/Audio/Plug-Ins/HAL/BlackHole2ch.driver" ]; then
    echo "  BlackHole is installed. Route output through it:"
    echo "    Audio MIDI Setup > + > Create Multi-Output Device"
    echo "    tick BOTH your speakers and BlackHole 2ch, then set it as"
    echo "    the system output. Just run ./olas2-gtk afterwards."
else
    echo "  BlackHole is NOT installed. Without it Olas2 can only hear the"
    echo "  microphone, not what the Mac is playing:"
    echo "    brew install --cask blackhole-2ch"
    echo "  Then create a Multi-Output Device in Audio MIDI Setup."
fi
echo
echo "  Check devices : ./olas2 --list-devices"
echo "  Sanity check  : ./olas2 --wav somefile.wav   (no audio hardware needed)"
echo "  Microphone    : ./olas2-gtk --device auto:input"
