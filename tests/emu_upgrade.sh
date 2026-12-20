#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Chord Jam FM-1 in emulation: one package's saved settings and patterns under another package, on both flash chips
# (nothing is installed anywhere)
#   1. OLD boots on an empty flash, the genre, key and tempo are changed and saved; NEW boots on that same flash:
#      the screen shows what it makes of them (kept, or a fresh start if they are not its own)
#   2. NEW: a step is written on the drums' pattern page, SAVE, power off; NEW boots again and opens the page: "yours"
#   tests/emu_upgrade.sh OLD.fwsc NEW.fwsc      (FM1_EMU_DIR: the folder with fm1-live; UP_OLD_KEYS: what is done and
#   saved on the old firmware)
set -e
cd "$(dirname "$0")/.."
E="${FM1_EMU_DIR:?FM1_EMU_DIR: the folder with fm1-live}"
OLD=$(cd "$(dirname "$1")" && pwd)/$(basename "$1"); NEW=$(cd "$(dirname "$2")" && pwd)/$(basename "$2")
W=build/emu_up
mkdir -p "$W/work"
for CHIP in p25q80 uc25hq80; do
  A=old_$CHIP.bin; F=flash_$CHIP.bin
  rm -f "$W/$A" "$W/$F"
  (cd "$W" && FM1_BENCH_KEYS="${UP_OLD_KEYS:-800:e6:5,1000:e0:2,1100:e5:-8,1500:SAVE,1650:SAVE^}" "$E/fm1-live" --fwsc "$OLD" --flash-chip $CHIP --flash $A --bench 2500 2>&1 | grep "flash:")
  (cd "$W" && FM1_BENCH_NOKEYS=1 FM1_NO_PLAY=1 "$E/fm1-live" --fwsc "$OLD" --flash-chip $CHIP --flash $A --shot 3200 --lcd-only > old_$CHIP.txt 2>&1 && cp work/lcd.ppm old_$CHIP.ppm)
  (cd "$W" && FM1_BENCH_NOKEYS=1 FM1_NO_PLAY=1 "$E/fm1-live" --fwsc "$NEW" --flash-chip $CHIP --flash $F --bench 1500 > /dev/null 2>&1)   # the new firmware's flash
  python3 -c "
import sys
a = open('$W/$A', 'rb').read(); b = bytearray(open('$W/$F', 'rb').read())
b[0xF4000:0xFD000] = a[0xF4000:0xFD000]      # the old firmware's patterns and settings, as the FM-1 has them after the update
open('$W/$F', 'wb').write(b)
print('$CHIP: settings sector of the old flash copied in,', sum(1 for x in a[0xFC000:0xFD000] if x != 0xFF), 'bytes written in it')"
  (cd "$W" && FM1_BENCH_NOKEYS=1 FM1_NO_PLAY=1 "$E/fm1-live" --fwsc "$NEW" --flash-chip $CHIP --flash $F --shot 3200 --lcd-only > new_$CHIP.txt 2>&1 && cp work/lcd.ppm new_$CHIP.ppm)
  (cd "$W" && cp $F keep_$CHIP.bin && FM1_BENCH_KEYS='2700:ARP,2800:ARP^' FM1_NO_PLAY=1 "$E/fm1-live" --fwsc "$NEW" --flash-chip $CHIP --flash keep_$CHIP.bin --shot 3600 --lcd-only > patold_$CHIP.txt 2>&1 && cp work/lcd.ppm patold_$CHIP.ppm)   # the pattern page as the old firmware left it
  (cd "$W" && FM1_BENCH_KEYS='2700:ARP,2800:ARP^,2900:n2,2950:n2^,3000:HOME,3050:HOME^,3100:SAVE,3250:SAVE^' "$E/fm1-live" --fwsc "$NEW" --flash-chip $CHIP --flash $F --bench 4200 2>&1 | grep "flash:")
  (cd "$W" && FM1_BENCH_KEYS='2700:ARP,2800:ARP^' FM1_NO_PLAY=1 "$E/fm1-live" --fwsc "$NEW" --flash-chip $CHIP --flash $F --shot 3600 --lcd-only > pat_$CHIP.txt 2>&1 && cp work/lcd.ppm pat_$CHIP.ppm)
done
python3 - "$W" <<'PY'
import sys
from pathlib import Path
from PIL import Image
w = Path(sys.argv[1])
for p in sorted(w.glob("*.ppm")):
    Image.open(p).resize((480, 480), Image.NEAREST).save(p.with_suffix(".png"))
    print("screen ->", p.with_suffix(".png"))
PY
