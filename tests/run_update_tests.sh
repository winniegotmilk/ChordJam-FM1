#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Dinghy's update-path tests (tests/run_tests.sh, the FM-1 part) on Chord Jam's package: the M-UPGRADE entry, the
# update loader's screen, the loader writing this build over another app (on the host, a fake flash), the installer.
set -e
export AC79_SDK="${AC79_SDK:-$HOME/fw-AC79_AIoT_SDK}"
cd "$(dirname "$0")/.."
OUT=build/host
mkdir -p "$OUT"
CC="cc -O1 -Wall -Wno-unused-function"
PKG="${1:-build/chordjam.fwsc}"
[ -f "$PKG" ] || { echo "run ./build.sh first"; exit 1; }
$CC -o "$OUT/ota_test" tests/ota_test.c
echo "== M-UPGRADE entry (FM-1)"; "$OUT/ota_test" "$PKG"
head -c 60000 build/chordjam.bin > "$OUT/old_app.bin"
python3 tools/fm1pkg_make.py "$OUT/old_app.bin" build/loader/ota.bin "$OUT/old.fwsc" >/dev/null
$CC -o "$OUT/ldr_screen_test" tests/ldr_screen_test.c
echo "== the update loader's screen"; "$OUT/ldr_screen_test" "$OUT"
$CC -o "$OUT/ldr_test" tests/ldr_test.c
echo "== the update loader: another app -> this build"; "$OUT/ldr_test" "$OUT/old.fwsc" "$PKG"
echo "== the installer"; python3 tests/install_test.py
echo "UPDATE TESTS PASSED"
