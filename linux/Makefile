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
MK_DIR      := $(dir $(abspath $(lastword $(MAKEFILE_LIST))))
OLAS_ROOT   ?= $(abspath $(MK_DIR)/..)
# whisper.cpp lives INSIDE this project now (tools/whisper.cpp), not in the
# sibling whisperpipe repo. The old default pointed at
# $(OLAS_ROOT)/../whisperpipe/linuxwhisperpipe/whisper.cpp, which no longer
# carries the submodule. Override WHISPER_DIR to build against another checkout.
WHISPER_DIR ?= $(abspath $(MK_DIR)/../tools/whisper.cpp)
BUILD_DIR   ?= $(WHISPER_DIR)/build
MODELS_DIR  ?= models
BIN         ?= olas2
GTK_BIN     ?= olas2-gtk

# --- options ---------------------------------------------------------------
# CPU only. There is deliberately no GPU backend: the model runs at RTF ~0.15
# on four cores, so an accelerator cannot produce a perceptible improvement.
# See ../core/plan.h for the measurement behind that decision.
WITH_WHISPER ?= 1
# auto = build the GUI when gtk4 is present, 1 = require it, 0 = CLI only.
GTK ?= auto

CC  ?= cc

# --- flags -----------------------------------------------------------------
# -fopenmp is mandatory: the ggml archives are built with GGML_OPENMP=ON and
# reference GOMP_*. This mirrors linuxwhisperpipe's Makefile.
CFLAGS_C := -O3 -fopenmp -pthread -std=c11 -Wall -Wextra -Wno-unused-parameter
INCLUDES := -I$(WHISPER_DIR)/include -I$(WHISPER_DIR)/ggml/include \
            -I.. -I../core -I../engine \
            -Isrc -Isrc/platform -Isrc/app -Isrc/ui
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

# --- PulseAudio detection --------------------------------------------------
# Live capture needs the PulseAudio development headers. Without them the build
# produces a binary that cannot hear anything, which is worse than not building:
# the old version let you compile it and then failed at runtime, after you had
# already fetched a 668 MB model.
#
# So a missing libpulse is a BUILD ERROR by default. `make WITH_PULSE=0` still
# allows a file-only build (--wav) for machines with no sound server, and CI.
WITH_PULSE ?= 1
PULSE_OK := $(shell pkg-config --exists libpulse 2>/dev/null && echo 1)

ifeq ($(PULSE_OK),1)
  DEFINES    += -DOLAS2_WITH_PULSE=1
  OS_SRC     := src/platform/capture.c src/platform/capture_pulse.c \
                src/platform/capture_file.c src/platform/update_http_posix.c
  PULSE_LIBS := $(shell pkg-config --libs libpulse)
  PULSE_CFLAGS := $(shell pkg-config --cflags libpulse)
else ifeq ($(WITH_PULSE),1)
  # $(error) fires at PARSE time, so it would block every target -- including
  # whisper-deps, which needs no audio at all. Defer it to the build targets
  # instead: check-deps already runs first for `all`, and these two lines make
  # an explicit `make olas2` fail with the same message.
  PULSE_MSG := libpulse development headers not found. Install them and re-run make:
  PULSE_MSG += Arch/CachyOS 'sudo pacman -S libpulse'
  PULSE_MSG += Debian/Ubuntu 'sudo apt install libpulse-dev'
  PULSE_MSG += Fedora 'sudo dnf install pulseaudio-libs-devel'
  PULSE_MSG += Or build file-only with: make WITH_PULSE=0
  ifneq ($(filter whisper-deps help clean distclean fetch-models,$(MAKECMDGOALS)),)
    # nothing to do: these targets do not link against libpulse
  else
    $(error $(PULSE_MSG))
  endif
else
  DEFINES    += -DOLAS2_WITH_PULSE=0
  OS_SRC     := src/platform/capture.c src/platform/capture_file.c \
                src/platform/update_http_posix.c
  PULSE_LIBS :=
  PULSE_CFLAGS :=
endif

# --- sources ---------------------------------------------------------------
# src/core and src/engine are portable and carry to Windows unchanged.
CORE_SRC := \
	../core/util.c \
	../core/audio.c \
	../core/lang.c \
	../core/config.c \
	../core/probe.c \
	../core/plan.c \
	../core/sink.c \
	../core/writer.c \
	../core/update.c

ENGINE_SRC := \
	../engine/engine.c \
	../engine/engine_parakeet.c \
	../engine/pipeline.c \
	../engine/vad.c

ifeq ($(WITH_WHISPER),1)
  ENGINE_SRC += ../engine/engine_whisper.c
endif

# Every object except the front ends.
LIB_SRC := $(CORE_SRC) $(ENGINE_SRC) $(OS_SRC)
CLI_SRC := src/app/main_cli.c
GTK_SRC := src/app/main_gtk.c src/ui/ui_gtk.c

# --- libraries -------------------------------------------------------------
WHISPER_LIB   := $(BUILD_DIR)/src/libwhisper.a
PARAKEET_LIB  := $(BUILD_DIR)/src/libparakeet.a
GGML_LIB      := $(BUILD_DIR)/ggml/src/libggml.a
GGML_CPU_LIB  := $(BUILD_DIR)/ggml/src/libggml-cpu.a
GGML_BASE_LIB := $(BUILD_DIR)/ggml/src/libggml-base.a

ALL_LIBS := $(WHISPER_LIB)
ifneq ($(wildcard $(PARAKEET_LIB)),)
  ALL_LIBS += $(PARAKEET_LIB)
endif
ALL_LIBS += $(GGML_LIB) $(GGML_CPU_LIB) $(GGML_BASE_LIB)

SYS_LIBS := $(PULSE_LIBS) -ldl -lm -lpthread -lstdc++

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
	@echo "make WITH_PULSE=0 file capture only (no live audio)"
	@echo "make test         model-free unit tests"
	@echo "make whisper-deps fetch + build the vendored whisper.cpp"
	@echo "make check-deps   report what is available"

no-gtk:
	@$(MAKE) GTK=0 WITH_PULSE=$(WITH_PULSE) WITH_WHISPER=$(WITH_WHISPER) all
gtk:
	@$(MAKE) GTK=1 WITH_PULSE=$(WITH_PULSE) WITH_WHISPER=$(WITH_WHISPER) all

# Report what the probe will see at build time. Only a missing whisper/ggml
# archive is fatal; GTK is an optional front end.
check-deps:
	@printf 'olas2 build configuration\n'
	@printf '  whisper.cpp : %s\n' '$(WHISPER_DIR)'
	@printf '  backend     : cpu (only backend; see ../core/plan.h)\n'
	@printf '  whisper eng.: %s\n' '$(WITH_WHISPER)'
	@printf '  pulseaudio  : %s\n' '$(if $(PULSE_OK),yes,NO - live capture unavailable)'
	@printf '  gtk4        : %s\n' '$(if $(GTK_HAVE),yes,no (CLI only))'
	@test -f '$(WHISPER_LIB)' || { \
	    printf '\nERROR: %s missing.\nBuild the vendored whisper.cpp first:\n  make whisper-deps\n' \
	        '$(WHISPER_LIB)'; exit 1; }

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
	    -DWHISPER_BUILD_EXAMPLES=OFF -DWHISPER_BUILD_TESTS=OFF
	@cmake --build '$(BUILD_DIR)' -j"$$(nproc)"
	@printf 'built whisper.cpp (%s)\n' '$(WHISPER_PIN)'

# Config stamp: relink when the detected feature set changes.
CONFIG_STAMP := .build-config
CONFIG_SIG   := pulse=$(PULSE_OK) gtk=$(GTK_HAVE) whisper=$(WITH_WHISPER) withpulse=$(WITH_PULSE) ver=$(VERSION)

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

$(BIN): $(LIB_SRC) $(CLI_SRC) $(ALL_LIBS) $(CONFIG_STAMP) | $(MODELS_DIR)
	@printf 'compiling %s ...\n' '$@'
	$(CC) $(CFLAGS_C) $(INCLUDES) $(DEFINES) $(PULSE_CFLAGS) \
	    -o $@ $(LIB_SRC) $(CLI_SRC) \
	    $(ALL_LIBS) $(SYS_LIBS)
	@printf 'built CLI  : %s\n' '$@'

ifeq ($(GTK),1)
$(GTK_BIN): $(LIB_SRC) $(GTK_SRC) $(ALL_LIBS) $(CONFIG_STAMP) | $(MODELS_DIR)
	@printf 'compiling %s ...\n' '$@'
	$(CC) $(CFLAGS_C) $(INCLUDES) $(DEFINES) $(PULSE_CFLAGS) $(GTK_CFLAGS) \
	    -o $@ $(LIB_SRC) $(GTK_SRC) \
	    $(ALL_LIBS) $(SYS_LIBS) $(GTK_LIBS)
	@printf 'built GUI  : %s\n' '$@'
endif

$(MODELS_DIR):
	@mkdir -p $(MODELS_DIR)

fetch-models: | $(MODELS_DIR)
	./tools/fetch-models.sh

# Model-free unit tests for the ring, segmenter, writer and language table.
# These link only core objects: no ggml, no model, no audio server.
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
	rm -f $(BIN) $(GTK_BIN) $(TEST_BIN) $(CONFIG_STAMP)

distclean: clean
	@echo "not removing $(BUILD_DIR): it belongs to the vendored whisper.cpp"
