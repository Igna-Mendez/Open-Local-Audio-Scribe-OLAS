#!/usr/bin/env bash
# fetch-models.sh — download the Olas2 models into ./models
#
# Parakeet TDT 0.6B v3 comes from ggml-org's GGUF repo, the same conversion the
# bundled examples/parakeet-cli documents. The Silero VAD model is whisper.cpp's
# own VAD file, which the same CLI uses for --vad.
#
# Everything can be overridden; nothing is downloaded twice.
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
MODELS="${MODELS_DIR:-$ROOT/models}"

PARAKEET_QUANT="${PARAKEET_QUANT:-q8_0}"
PARAKEET_REPO="${PARAKEET_REPO:-ggml-org/parakeet-GGUF}"
PARAKEET_FILE="ggml-parakeet-tdt-0.6b-v3-${PARAKEET_QUANT}.bin"

# Whisper fallback, only fetched with WHISPER=1. small-q8_0 is the sweet spot:
# ~264 MB, comfortably real-time on a laptop CPU, 99 languages.
WHISPER="${WHISPER:-0}"
WHISPER_REPO="${WHISPER_REPO:-ggerganov/whisper.cpp}"
WHISPER_FILE="${WHISPER_FILE:-ggml-small-q8_0.bin}"

# Silero VAD: tiny, and it is what makes segmentation good. Not optional in
# spirit, but Olas2 falls back to an energy gate if it is missing.
VAD_REPO="${VAD_REPO:-ggml-org/whisper-vad}"
VAD_FILE="${VAD_FILE:-ggml-silero-v5.1.2.bin}"

die() { printf 'error: %s\n' "$*" >&2; exit 1; }

need() {
    command -v "$1" >/dev/null 2>&1 || die "'$1' not found. Install it or download \
$2 by hand into $MODELS/"
}

dl() {
    # dl <repo> <file> <dest>
    local repo="$1" file="$2" dest="$3"
    if [[ -s "$dest" ]]; then
        printf 'have  %s (%s)\n' "$(basename "$dest")" "$(du -h "$dest" | cut -f1)"
        return 0
    fi
    printf 'fetch %s <- %s\n' "$file" "$repo"
    local url="https://huggingface.co/${repo}/resolve/main/${file}"
    if command -v hf >/dev/null 2>&1; then
        hf download "$repo" "$file" --local-dir "$(dirname "$dest")" >/dev/null
        # hf puts it at <dir>/<file>; move if the names differ.
        if [[ -f "$(dirname "$dest")/$file" && "$(dirname "$dest")/$file" != "$dest" ]]; then
            mv "$(dirname "$dest")/$file" "$dest"
        fi
    elif command -v curl >/dev/null 2>&1; then
        curl -L --fail --progress-bar -o "$dest.part" "$url"
        mv "$dest.part" "$dest"
    elif command -v wget >/dev/null 2>&1; then
        wget -q --show-progress -O "$dest.part" "$url"
        mv "$dest.part" "$dest"
    else
        die "need one of: hf (huggingface-cli), curl, wget"
    fi
    printf 'ok    %s (%s)\n' "$(basename "$dest")" "$(du -h "$dest" | cut -f1)"
}

mkdir -p "$MODELS"

printf 'Olas2 models -> %s\n\n' "$MODELS"

# Parakeet. If the requested quant is not published, fall back to f16 and say so
# rather than failing with a 404.
if ! dl "$PARAKEET_REPO" "$PARAKEET_FILE" "$MODELS/parakeet-tdt-0.6b-v3-${PARAKEET_QUANT}.gguf" 2>/dev/null; then
    printf 'note: %s not available; trying f16\n' "$PARAKEET_FILE"
    PARAKEET_QUANT=f16
    PARAKEET_FILE="ggml-parakeet-tdt-0.6b-v3-f16.bin"
    dl "$PARAKEET_REPO" "$PARAKEET_FILE" "$MODELS/parakeet-tdt-0.6b-v3-f16.gguf"
fi

dl "$VAD_REPO" "$VAD_FILE" "$MODELS/$VAD_FILE"

if [[ "$WHISPER" == "1" ]]; then
    dl "$WHISPER_REPO" "$WHISPER_FILE" "$MODELS/$WHISPER_FILE"
fi

printf '\ndone. Olas2 looks for:\n'
printf '  models/parakeet-tdt-0.6b-v3-%s.gguf\n' "$PARAKEET_QUANT"
printf '  models/%s\n' "$VAD_FILE"
[[ "$WHISPER" == "1" ]] && printf '  models/%s\n' "$WHISPER_FILE"

# Remind about the naming the binary expects, so a manual download still works.
printf '\nIf you downloaded by hand, name the Parakeet file\n'
printf '  parakeet-tdt-0.6b-v3-<quant>.gguf\n'
printf 'and pass it explicitly with --model if it differs.\n'
