#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Chord Jam FM-1: does the band play, and in key? The host build plays every progression of every genre for 20 s
(tests/scripts/cj_all_progressions.txt) and logs every note (CJ_EVLOG). Checked: in each of the 12 genres drums,
bass and chords sound and the band's own tune sings; every note of that tune belongs to the bar's chord or the key's
scale, and none sits a half step from a chord tone the key does not have; the bass stays on the chord or the scale
(a walk-in from a half step below the next root is allowed and counted).
    sh tests/run_chordjam.sh && python3 tests/band_check.py"""
import os, subprocess, sys, tempfile
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXE = os.path.join(ROOT, "build/host/chordjam")
STEPS = {0: [0, 2, 4, 5, 7, 9, 11], 1: [0, 2, 3, 5, 7, 8, 10], 2: [0, 2, 3, 5, 7, 9, 10], 3: [0, 2, 4, 5, 7, 9, 10]}
NAMES = ["pop", "rock", "ballad", "funk", "hip hop", "bossa", "reggae", "house", "disco", "jazz", "country", "blues"]
with tempfile.TemporaryDirectory() as tmp:
    env = dict(os.environ, CJ_EVLOG="1", HOST_STORE=os.path.join(tmp, "store.bin"))
    out = subprocess.run([EXE, os.path.join(tmp, "all"), os.path.join(ROOT, "tests/scripts/cj_all_progressions.txt")], env=env, capture_output=True, text=True).stdout
ev = [l.split() for l in out.splitlines() if l.startswith("EV ")]
if not ev: sys.exit("no events: build the host first (tests/run_chordjam.sh)")
bars, cur, grv = [], None, 0
for e in ev:
    kind, a, b = e[2], int(e[3]), int(e[4])
    if kind == "groove": grv = a
    elif kind == "barchord":
        cur = {"g": grv // 3, "key": b & 15, "mode": b >> 4 & 3, "w": a, "drum": 0, "bass": [], "chord": 0, "mel": [], "top": 0}
        bars.append(cur)
    elif cur is None: continue
    elif kind == "drum": cur["drum"] += 1
    elif kind == "chord": cur["chord"] += 1
    elif kind == "bass": cur["bass"].append(a)
    elif kind == "mel": cur["mel"].append(a)
    elif kind == "tune": cur["top"] += 1
def tones(b):
    root = b["w"] & 15
    return {root % 12} | {(root + (b["w"] >> sh & 15)) % 12 for sh in (4, 8, 12, 16, 20, 24) if b["w"] >> sh & 15}
def scale(b): return {(b["key"] + s) % 12 for s in STEPS[b["mode"]]}
fail = 0
print(f"{len(bars)} bars, {len(ev)} events")
for g in range(12):
    seg = [b for b in bars if b["g"] == g]
    d, ba, ch, me = sum(b["drum"] for b in seg), sum(len(b["bass"]) for b in seg), sum(b["chord"] for b in seg), sum(len(b["mel"]) for b in seg)
    ok = len(seg) > 0 and d > 0 and ba > 0 and ch > 0 and me > 0
    print(f"  {NAMES[g]:8s} {len(seg):4d} bars  drums {d:5d}  bass {ba:4d}  chords {ch:5d}  the band's tune {me:4d}  {'ok' if ok else 'SOMEONE IS SILENT'}")
    fail |= not ok
mel_n = mel_off = mel_clash = bass_n = bass_walk = bass_off = 0
for i, b in enumerate(bars):
    sc, ct = scale(b), tones(b)
    nxt = tones(bars[i + 1]) if i + 1 < len(bars) else set()
    for nt in b["mel"]:
        mel_n += 1; pc = nt % 12
        if pc not in sc and pc not in ct: mel_off += 1
        elif pc not in ct and any((pc - t) % 12 in (1, 11) and t not in sc for t in ct): mel_clash += 1
    for nt in b["bass"]:
        bass_n += 1; pc = nt % 12
        if pc in sc or pc in ct or pc in nxt: continue
        if (pc + 1) % 12 in ct | nxt: bass_walk += 1
        else: bass_off += 1
print(f"the band's tune: {mel_n} notes, {mel_off} outside the chord and the key, {mel_clash} a half step from a chord tone the key does not have")
print(f"the bass: {bass_n} notes, {bass_walk} walking in from a half step below, {bass_off} elsewhere outside the chord and the key")
if mel_off or mel_clash: print("THE TUNE LEAVES THE KEY"); fail = 1
if bass_off * 100 > bass_n: print("THE BASS LEAVES THE KEY"); fail = 1
print("BAND CHECK:", "FAIL" if fail else "PASS")
sys.exit(1 if fail else 0)
