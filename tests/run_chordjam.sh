#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Chord Jam FM-1 on this computer: build/host/demo.wav, the screens as PNG, a measurement of the sound.
#   tests/run_chordjam.sh [script]       (default tests/scripts/cj_demo.txt)
# HOST_STORE keeps the settings in build/host/store.bin between runs: a second run starts where the first saved.
set -e
cd "$(dirname "$0")/.."
mkdir -p build/host
SCRIPT="${1:-tests/scripts/cj_demo.txt}"
cc -O2 -Wall -Wno-unused-function -DDINGHY_HOST -DAPP_VER="\"${APP_VER:-dev}\"" -Ifirmware/hal -Ifirmware/src -Ifirmware/gen \
   -o build/host/chordjam firmware/src/chordjam.c
rm -f build/host/demo-*.ppm build/host/demo-*.png
HOST_STORE="${HOST_STORE:-build/host/store.bin}" build/host/chordjam build/host/demo "$SCRIPT"
python3 - <<'PY'
from pathlib import Path
from PIL import Image
for p in sorted(Path("build/host").glob("demo-*.ppm")):
    Image.open(p).resize((480, 480), Image.NEAREST).save(p.with_suffix(".png"))
    p.unlink()
    print("screen ->", p.with_suffix(".png"))
PY
python3 tools/wavcheck.py build/host/demo.wav
