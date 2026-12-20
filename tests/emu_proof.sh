#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Chord Jam FM-1 in emulation (no FM-1 needed, nothing is installed anywhere):
#   1. fm1-chiptest: boot, save and reboot on both flash chips (stock Puya 0x856014, newer UC25HQ80 0xB36014)
#   2. fm1-emu on the UC25HQ80, the heaviest case: the whole band busier and louder (FEEL), endless, a held chord, two
#      melody notes, a pattern page with two steps written; then the GLOBAL page with the worst audio block (dsp)
#   3. fm1-live on the UC25HQ80: change the genre, key, tempo, dice, SAVE; power off; boot the same flash -> screen
#   FM1_EMU_DIR    the fm1-emu release folder (fm1-emu, fm1-live; github.com/joakimeriksson/fm1-emu)
#   FM1_CHIPTEST   the fm1-chiptest script (github.com/kidbee85-beep/fm1-chiptest)
set -e
cd "$(dirname "$0")/.."
E="${FM1_EMU_DIR:?FM1_EMU_DIR: the folder with fm1-emu and fm1-live}"
CT="${FM1_CHIPTEST:?FM1_CHIPTEST: the fm1-chiptest script}"
FW=build/chordjam.fwsc
W=build/emu
mkdir -p "$W/work"
python3 "$CT" --firmware "$FW" --chips p25q80,uc25hq80 --emu-dir "$E" --json "$W/chiptest.json" | tail -11
(cd "$W" && "$E/fm1-emu" --fwsc ../chordjam.fwsc --flash-chip uc25hq80 --ms 24000 --steps 80000000000 \
   --keys '300:GLO,400:enc4:+14,500:enc3:+10,600:HOME,800:PLAY,1500:SEQ,4000-9000:n9,4100-9000:n1,4200-9000:n3,4500-9000:n14,4600-9000:n16,12000:ARP,12300:n2,12400:n6,22000:GLO,22200:GLO,22400:GLO,22600:GLO' \
   --snap 6000,14000,23500 --wav emu.wav > emu.txt 2>&1)
grep -E "in an ISR|^time " "$W/emu.txt"
# 2b. funk with FEEL louder and busier (ghost strokes, dead notes, horn answers), 20 s: the BAND page shows the longest a
#     pass took to write and how many bars began without their tune
(cd "$W" && "$E/fm1-emu" --fwsc ../chordjam.fwsc --flash-chip uc25hq80 --ms 22500 --steps 80000000000 \
   --keys '300:enc6:+3,400:GLO,450:enc2:+8,500:enc3:+8,600:HOME,800:PLAY,20000:GLO,20300:GLO,20600:GLO,20900:GLO' --snap 22000 > emu_rnb.txt 2>&1)
grep -E "in an ISR" "$W/emu_rnb.txt" | sed 's/^/funk, busier: /'
rm -f "$W/flash_uc.bin"
(cd "$W" && FM1_BENCH_KEYS='800:e6:3,1000:e0:2,1100:e5:-8,1200:EDIT,1300:ARP,1350:n2,1380:n2^,1400:HOME,1500:SAVE,1650:SAVE^' \
   "$E/fm1-live" --fwsc ../chordjam.fwsc --flash-chip uc25hq80 --flash flash_uc.bin --bench 2500 2>&1 | grep "flash:")
H1=$(shasum "$W/flash_uc.bin" | cut -c1-16)
(cd "$W" && FM1_BENCH_NOKEYS=1 FM1_NO_PLAY=1 "$E/fm1-live" --fwsc ../chordjam.fwsc --flash-chip uc25hq80 --flash flash_uc.bin \
   --shot 1500 --lcd-only > live.txt 2>&1 && cp work/lcd.ppm after_power_cycle.ppm)
echo "flash before the power cycle $H1, after $(shasum "$W/flash_uc.bin" | cut -c1-16) (the same: nothing written at boot)"
python3 - "$W" <<'PY'
import sys
from pathlib import Path
from PIL import Image
w = Path(sys.argv[1])
for p in sorted(w.glob("work/lcd_*.bmp")) + [w / "after_power_cycle.ppm"]:
    q = w / (p.stem + ".png")
    Image.open(p).resize((480, 480), Image.NEAREST).save(q)
    print("screen ->", q)
PY
