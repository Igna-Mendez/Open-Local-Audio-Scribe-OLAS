# Olas2 — real-time multilingual speech-to-text
#
# Engine: Parakeet TDT 0.6B v3 (25 European languages incl. Spanish + English,
# auto-detected, ONE model for all of them). Whisper is an optional fallback for
# the languages Parakeet does not cover.
#
# Built against the whisper.cpp tree in the sibling repo, because parakeet.cpp,
# whisper.cpp, the ggml backends and the Silero VAD all live there.
#
#   make              # CLI + GTK window (GTK built if gtk4 is found)
#   make gtk          # require the GTK window
#   make no-gtk       # CLI only
#   make test         # model-free unit tests, no model or sound card needed
#   make fetch-models # download Parakeet + Silero VAD
#
# The binaries are self-contained: static archives, no LD_LIBRARY_PATH.

# --- paths -----------------------------------------------------------------
# Resolved from this Makefile's own location, so it works from any cwd.
# The vendored whisper.cpp tree lives ONCE at the repository root
# (<repo>/tools/whisper.cpp) and is shared by all three platform builds, so it
# is not duplicated per-OS. 
MK_DIR      := $(dir $(abspath $(lastword $(MAKEFILE_LIST))))
OLAS_ROOT   ?= $(abspath $(MK_DIR)/..)
# whisper.cpp lives INSIDE this project now (tools/whisper.cpp), not in the
# sibling whisperpipe repo. The old default pointed at
# $(OLAS_ROOT)/../whisperpipe/linuxwhisperpipe/whisper.cpp, which no longer
# carries the submodule. Override WHISPER_DIR to build against another checkout.
WHISPER_DIR ?= $(abspath $(MK_DIR)/../tools/whisper.cpp)
BUILD_DIR   ?= $(WHISPER_DIR)/build
MODELS_DIR  ?= ../models
BIN         ?= olas2
GTK_BIN     ?= olas2-gtk

# --- options ---------------------------------------------------------------
# CPU only. There is deliberately no GPU backend: the model runs at RTF ~0.15
# on four cores, so an accelerator cannot produce a perceptible improvement.
# See src/core/plan.h for the measurement behind that decision.
WITH_WHISPER ?= 1
# auto = build the GUI when gtk4 is present, 1 = require it, 0 = CLI only.
GTK ?= auto

# --- Platform detection ---------------------------------------------------
# Hard requirement: this tree is the macOS port. Fail early and clearly rather
# than half-building with the wrong toolchain.
UNAME_S := $(shell uname -s)
ifeq ($(UNAME_S),Darwin)
  PLATFORM = macos
else
  $(error olas2-macos requires macOS (uname -s reported '$(UNAME_S)'). \
Use the olas2-linux tree to build on Linux.)
endif

# --- Compiler selection ---------------------------------------------------
#
# macOS builds with Apple clang for EVERYTHING. There is no Homebrew GCC
# requirement and no -fopenmp anywhere.
#
# The earlier design assumed ggml was built with OpenMP and therefore needed
# Homebrew GCC to link against libgomp. That assumption was wrong, and acting on
# it broke the build twice over:
#
#   1. ggml ships an Objective-C Metal backend (ggml/src/ggml-metal/*.m).
#      Homebrew gcc@13 provides a vestigial 'cc1obj' frontend that rejects
#      blocks, @autoreleasepool, @available and __bridge, producing thousands of
#      bogus errors in code we do not own.
#   2. clang cannot link libgomp's GOMP_* symbols, so mixing the two compilers
#      produced a link mismatch.
#
# setup-macos.sh now builds whisper.cpp/ggml with clang and -DGGML_OPENMP=OFF,
# so clang links cleanly and the whole toolchain is consistent.
ifeq ($(PLATFORM),macos)
  # IMPORTANT: invoke clang THROUGH xcrun, not by its absolute path.
  #
  # /Library/Developer/CommandLineTools/usr/bin/clang is the legacy driver shim
  # Apple has shipped since Xcode 4.3. It is not the real compiler: run directly
  # it has no SDK sysroot, so even `#include <stdio.h>` fails with
  # "fatal error: 'stdio.h' file not found". `xcrun` is the supported entry point
  # and adds -isysroot / -resource-dir for the active toolchain automatically.
  #
  # If xcrun is absent we fall back to plain `clang`/`clang++` on PATH (a Homebrew
  # llvm install), which is self-contained and needs no sysroot injection.
  XCRUN := $(shell command -v xcrun 2>/dev/null)
  ifneq ($(XCRUN),)
    CC  := xcrun --sdk macosx clang
    CXX := xcrun --sdk macosx clang++
  else
    CC  := clang
    CXX := clang++
  endif
endif

# --- flags -----------------------------------------------------------------
# No -fopenmp: whisper.cpp/ggml is configured with -DGGML_OPENMP=OFF and built by
# Apple clang, which has no libgomp. Adding it here would fail outright.
#
# -std=gnu11, not c11. Strict ISO C hides the BSD typedefs (u_int, u_char,
# u_short) that <sys/sysctl.h> -> sys/ucred.h -> sys/proc.h depend on, even when
# _DARWIN_C_SOURCE is defined. gnu11 keeps them visible, which is what Apple's
# own headers expect.
CSTD     := -std=gnu11
CFLAGS_C := -O3 -pthread $(CSTD) -Wall -Wextra -Wno-unused-parameter
CXXFLAGS := -O3 -pthread -std=c++17 -Wall -Wextra -Wno-unused-parameter
INCLUDES := -I$(WHISPER_DIR)/include -I$(WHISPER_DIR)/ggml/include \
            -I.. -I../core -I../engine \
            -Isrc -Isrc/platform -Isrc/app -Isrc/ui
# Version and update repo are baked into the binary: the update check compares
# OLAS2_VERSION against the newest GitHub release and opens OLAS2_UPDATE_REPO.
# Bump VERSION for a release; the check is silent when the two match.
VERSION     ?= 2.0.1
UPDATE_REPO ?= Igna-Mendez/Open-Local-Audio-Scribe-OLAS
DEFINES  := -DOLAS2_WITH_WHISPER=$(WITH_WHISPER) \
            -DOLAS2_VERSION=\"$(VERSION)\" \
            -DOLAS2_UPDATE_REPO=\"$(UPDATE_REPO)\"

# --- GTK detection ---------------------------------------------------------
GTK_HAVE := $(shell pkg-config --exists gtk4 2>/dev/null && echo 1)
ifeq ($(GTK),auto)
  GTK := $(if $(GTK_HAVE),1,0)
endif
ifeq ($(GTK),1)
  ifeq ($(GTK_HAVE),)
    $(error GTK=1 but gtk4 pkg-config not found. Install the GTK4 development \
headers, or run: make no-gtk)
  endif
  GTK_CFLAGS := $(shell pkg-config --cflags gtk4)
  GTK_LIBS   := $(shell pkg-config --libs gtk4)
endif

# --- Platform-specific audio capture -------------------------------------
# This tree targets macOS only. Core Audio (via miniaudio) is the live backend
# and capture_file.c handles WAV input. There is no PulseAudio branch here: the
# Linux tree carries its own capture_pulse.c, and shipping it in the macOS port
# would mean ~600 lines that are never compiled or tested by this build.
ifeq ($(PLATFORM),macos)
  DEFINES  += -DOLAS2_PLATFORM_MACOS=1
  OS_SRC   := src/platform/capture.c src/platform/capture_file.c
  # capture_mac.m and miniaudio_impl.m pull in Core Audio headers that declare
  # Objective-C block types (`void (^)(...)`). They must be compiled as
  # Objective-C, which clang does natively.
  # update_http_mac.m is also Objective-C (NSURLSession).
  MAC_OBJC := src/platform/capture_mac.m src/platform/miniaudio_impl.m \
              src/app/update_http_mac.m
  OBJC_CC  := $(CC)
  OBJC_OBJ := .objc-capture_mac.o .objc-miniaudio_impl.o .objc-update_http_mac.o
else
  $(error This tree is the macOS port; it only builds on Darwin. \
Use olas2-linux for Linux builds.)
endif

# --- sources ---------------------------------------------------------------
#
# The portable half lives in ../core and ../engine — ONE copy shared by the
# macOS, Linux and Windows builds. Nothing platform-specific may go there.
# This directory holds only the macOS layer: Core Audio capture and the GTK
# front end. Building macOS therefore never needs the Linux or Windows files.
SHARED := ..
CORE_SRC := \
	$(SHARED)/core/util.c \
	$(SHARED)/core/audio.c \
	$(SHARED)/core/lang.c \
	$(SHARED)/core/config.c \
	$(SHARED)/core/probe.c \
	$(SHARED)/core/plan.c \
	$(SHARED)/core/sink.c \
	$(SHARED)/core/writer.c \
	$(SHARED)/core/update.c

ENGINE_SRC := \
	$(SHARED)/engine/engine.c \
	$(SHARED)/engine/engine_parakeet.c \
	$(SHARED)/engine/pipeline.c \
	$(SHARED)/engine/vad.c

ifeq ($(WITH_WHISPER),1)
  ENGINE_SRC += $(SHARED)/engine/engine_whisper.c
endif

# Every object except the front ends.
LIB_SRC := $(CORE_SRC) $(ENGINE_SRC) $(OS_SRC)
CLI_SRC := src/app/main_cli.c
GTK_SRC := src/app/main_gtk.c src/ui/ui_gtk.c

# --- libraries -------------------------------------------------------------
# order matters: the most dependent archive first, ggml-base last.
WHISPER_LIB   := $(BUILD_DIR)/src/libwhisper.a
PARAKEET_LIB  := $(BUILD_DIR)/src/libparakeet.a
# ggml's registry (libggml.a) references ggml_backend_metal_reg() and
# ggml_backend_blas_reg(). Those live in libggml-metal.a / libggml-blas.a, which
# exist only because setup-macos.sh configures with -DGGML_METAL=ON. The CPU
# build has no such archives, so they are picked up only if present.
GGML_METAL_LIB := $(BUILD_DIR)/ggml/src/ggml-metal/libggml-metal.a
GGML_BLAS_LIB  := $(BUILD_DIR)/ggml/src/ggml-blas/libggml-blas.a
GGML_LIB      := $(BUILD_DIR)/ggml/src/libggml.a
GGML_CPU_LIB  := $(BUILD_DIR)/ggml/src/libggml-cpu.a
GGML_BASE_LIB := $(BUILD_DIR)/ggml/src/libggml-base.a

ALL_LIBS := $(WHISPER_LIB)
ifneq ($(wildcard $(PARAKEET_LIB)),)
  ALL_LIBS += $(PARAKEET_LIB)
endif
# Backend registries must be resolvable from libggml.a, so these archives
# precede it on the link line (linkers resolve left to right).
#
# They are not optional. ggml-backend-reg.cpp calls ggml_backend_metal_reg()
# and ggml_backend_blas_reg() whenever GGML_USE_METAL / GGML_USE_BLAS are set,
# and CMake sets both on macOS. Omitting either archive yields
# "Undefined symbols: _ggml_backend_metal_reg".
ALL_LIBS += $(GGML_METAL_LIB) $(GGML_BLAS_LIB)
ALL_LIBS += $(GGML_LIB) $(GGML_CPU_LIB) $(GGML_BASE_LIB)

# macOS: no separate libdl, and clang links libc++ (NOT libstdc++, which is
# not present for clang on macOS). Metal/Foundation come from the SDK; the
# -framework flags are needed because ggml-metal is a real Metal client.
# -lc++ is essential: whisper.cpp and ggml are C++, so the link needs libc++
# (std::__1::*, operator new/delete, __cxa_*, __gxx_personality_v0). Dropping
# -lstdc++ without adding this is what produced a screen full of
# "Undefined symbols ... std::__1::". clang links libc++, not libstdc++.
#
# ggml-cpu calls the vDSP_* routines               -> Accelerate
# libggml-metal is a real Metal client; its own CMakeLists does
#   find_library(METAL / METALKIT / FOUNDATION REQUIRED)
# so all three are needed, not just Metal.
SYS_LIBS := -lm -lpthread -lc++ \
            -framework Accelerate \
            -framework Metal -framework MetalKit \
            -framework Foundation -framework CoreFoundation

# --- targets ---------------------------------------------------------------
.PHONY: all clean distclean fetch-models help check-deps no-gtk gtk test whisper-deps

ifeq ($(GTK),1)
all: check-deps $(BIN) $(GTK_BIN)
else
all: check-deps $(BIN)
endif

help:
	@echo "make              CLI + GTK window (GTK if gtk4 is present)"
	@echo "make gtk          require the GTK window"
	@echo "make no-gtk       CLI only"
	@echo "make test         model-free unit tests"
	@echo "make whisper-deps fetch + build the vendored whisper.cpp"
	@echo "make check-deps   report what is available"

no-gtk:
	@$(MAKE) GTK=0 WITH_WHISPER=$(WITH_WHISPER) all
gtk:
	@$(MAKE) GTK=1 WITH_WHISPER=$(WITH_WHISPER) all

# Report what the probe will see at build time. Only a missing whisper/ggml
# archive is fatal; GTK is an optional front end.
check-deps:
	@printf 'olas2 build configuration\n'
	@printf '  platform    : %s\n' '$(PLATFORM)'
	@printf '  compiler    : %s\n' '$(CC)'
	@printf '  whisper.cpp : %s\n' '$(WHISPER_DIR)'
	@printf '  backend     : cpu (only backend; see src/core/plan.h)\n'
	@printf '  whisper eng.: %s\n' '$(WITH_WHISPER)'
	@printf '  gtk4        : %s\n' '$(if $(GTK_HAVE),yes,no (CLI only))'
	@test -f '$(WHISPER_LIB)' || { \
	    printf '\nERROR: %s missing.\nBuild the vendored whisper.cpp first:\n  ./setup-macos.sh   (or: make whisper-deps)\n' \
	        '$(WHISPER_LIB)'; exit 1; }
	@for lib in '$(GGML_LIB)' '$(GGML_CPU_LIB)' '$(GGML_BASE_LIB)'; do \
	    test -f "$$lib" || { \
	        printf '\nERROR: %s missing.\n' "$$lib"; \
	        printf 'Build the vendored whisper.cpp first:\n'; \
	        printf '  ./setup-macos.sh   (or: make whisper-deps)\n'; \
	        exit 1; }; \
	done
	@if [ ! -f '$(GGML_METAL_LIB)' ]; then \
	    printf '  NOTE: libggml-metal.a absent - whisper.cpp was built without\n'; \
	    printf '        -DGGML_METAL=ON. Fine for a CPU build, but the link will\n'; \
	    printf '        fail on ggml_backend_metal_reg unless you rebuild with\n'; \
	    printf '        ./setup-macos.sh.\n'; \
	fi

# Fetch and build the vendored whisper.cpp (Parakeet runtime + ggml + Silero VAD).
#
# Pinned to the commit this project was developed against. Re-running is cheap:
# the clone is skipped if present and cmake is a no-op when nothing changed.
WHISPER_PIN := 307869af285d7f6f689ba100b3515e2d1b3feb05
WHISPER_REPO := https://github.com/ggml-org/whisper.cpp.git

whisper-deps:
	@if [ ! -d '$(WHISPER_DIR)/.git' ]; then \
	    printf 'cloning whisper.cpp -> %s\n' '$(WHISPER_DIR)'; \
	    git clone --depth 1 '$(WHISPER_REPO)' '$(WHISPER_DIR)'; \
	fi
	@cd '$(WHISPER_DIR)' && git fetch --depth 1 origin '$(WHISPER_PIN)' 2>/dev/null && \
	    git checkout -q '$(WHISPER_PIN)'
	@cmake -S '$(WHISPER_DIR)' -B '$(BUILD_DIR)' -DCMAKE_BUILD_TYPE=Release \
	    -DBUILD_SHARED_LIBS=OFF -DGGML_NATIVE=ON -DGGML_CPU=ON \
	    -DCMAKE_C_COMPILER='$(CC)' -DCMAKE_CXX_COMPILER='$(CXX)' \
	    -DWHISPER_BUILD_EXAMPLES=OFF -DWHISPER_BUILD_TESTS=OFF
	@cmake --build '$(BUILD_DIR)' -j"$$(sysctl -n hw.ncpu 2>/dev/null || nproc)"
	@printf 'built whisper.cpp (%s)\n' '$(WHISPER_PIN)'

# Config stamp: relink when the detected feature set changes.
CONFIG_STAMP := .build-config
CONFIG_SIG   := platform=macos gtk=$(GTK_HAVE) whisper=$(WITH_WHISPER) ver=$(VERSION)

$(CONFIG_STAMP): FORCE
	@printf '%s' '$(CONFIG_SIG)' > $@.tmp; \
	if ! cmp -s $@.tmp $@ 2>/dev/null; then \
	    mv $@.tmp $@; \
	    printf 'build configuration changed -> full rebuild\n'; \
	else \
	    rm -f $@.tmp; \
	fi

.PHONY: FORCE
FORCE:

# macOS is a two-stage build, though both stages use clang:
#
#   Stage 1  clang -c        the two Objective-C files -> .o
#   Stage 2  clang           every C file + those .o  -> the binary
#
# The split exists because the audio code is Objective-C (the Core Audio headers
# declare block types) while the rest of the project is C. One compiler, two
# languages.
.objc-capture_mac.o: src/platform/capture_mac.m src/platform/capture_mac.h
	@printf 'objc    : %s\n' '$<'
	$(OBJC_CC) -c -O2 -fobjc-arc -pthread $(INCLUDES) $(DEFINES) -o $@ $<

.objc-miniaudio_impl.o: src/platform/miniaudio_impl.m
	@printf 'objc    : %s\n' '$<'
	$(OBJC_CC) -c -O2 -pthread $(INCLUDES) $(DEFINES) -o $@ $<

.objc-update_http_mac.o: src/app/update_http_mac.m
	@printf 'objc    : %s\n' '$<'
	$(OBJC_CC) -c -O2 -pthread $(INCLUDES) $(DEFINES) -o $@ $<

$(BIN): $(LIB_SRC) $(CLI_SRC) $(OBJC_OBJ) $(ALL_LIBS) $(CONFIG_STAMP) | $(MODELS_DIR)
	@printf 'compiling %s ...\n' '$@'
	$(CC) $(CFLAGS_C) $(INCLUDES) $(DEFINES) \
	    -o $@ $(LIB_SRC) $(CLI_SRC) $(OBJC_OBJ) \
	    $(ALL_LIBS) $(SYS_LIBS)
	@printf 'built CLI  : %s\n' '$@'

ifeq ($(GTK),1)
# The GUI links the same capture layer, so it needs the Objective-C objects too.
$(GTK_BIN): $(LIB_SRC) $(GTK_SRC) $(OBJC_OBJ) $(ALL_LIBS) $(CONFIG_STAMP) | $(MODELS_DIR)
	@printf 'compiling %s ...\n' '$@'
	$(CC) $(CFLAGS_C) $(INCLUDES) $(DEFINES) $(GTK_CFLAGS) \
	    -o $@ $(LIB_SRC) $(GTK_SRC) $(OBJC_OBJ) \
	    $(ALL_LIBS) $(SYS_LIBS) $(GTK_LIBS)
	@printf 'built GUI  : %s\n' '$@'
endif

$(MODELS_DIR):
	@mkdir -p $(MODELS_DIR)

fetch-models: | $(MODELS_DIR)
	../tools/fetch-models.sh

# Model-free unit tests for the ring, segmenter, writer and language table.
# These link only core objects: no ggml, no model, no audio server.
# The tests live in ../tests and are shared by all three platforms: the
# behaviour they cover (segmentation, number words, language tags) is portable.
TEST_BIN := ../tests/test_pipeline
TEST_SRC := ../tests/test_pipeline.c ../core/audio.c ../engine/vad.c \
            ../core/update.c \
            ../core/writer.c ../core/lang.c ../core/util.c ../core/config.c \
            ../core/plan.c ../tests/stub_probe.c \
            ../tests/stub_update_http.c

test: $(TEST_BIN)
	@./$(TEST_BIN)

$(TEST_BIN): $(TEST_SRC) ../core/audio.h ../engine/vad.h ../core/writer.h \
             ../core/lang.h ../core/util.h ../core/config.h
	$(CC) $(CFLAGS_C) $(INCLUDES) -o $@ $(TEST_SRC) -lm

clean:
	rm -f $(BIN) $(GTK_BIN) $(TEST_BIN) $(CONFIG_STAMP) $(OBJC_OBJ)

distclean: clean
	@echo "not removing $(BUILD_DIR): it belongs to the vendored whisper.cpp"
