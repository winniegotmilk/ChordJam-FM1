#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Chord Jam FM-1: which existing DX7 voices come closest to the sampled instruments?
Every voice of every 32-voice bank (.syx, 4104 bytes) in a folder is played by build/fm6_cli (the firmware's own
FM6 engine) and compared with the reference notes of each role (fm_fit.py's measure: the mean difference of the
spectra over time in dB, level matched). First on one note for every voice, then on all the role's notes for the
best 30. The roles' current patches are measured the same way.
   python tools/fmfit/dx_scan.py BANKS_DIR REFS_DIR OUT.json [ROLE ...]        (numpy)"""
import json, os, sys
from multiprocessing import Pool
import numpy as np
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE)
import fm_fit as F
def unpack(b):                                  # the bank's 128-byte record -> the 155-byte single voice (OP6 first)
    v = []
    for o in range(6):
        p = b[o * 17:o * 17 + 17]
        v += list(p[0:11]) + [p[11] & 3, (p[11] >> 2) & 3, p[12] & 7, p[13] & 3, (p[13] >> 2) & 7, p[14], p[15] & 1, (p[15] >> 1) & 31, p[16], (p[12] >> 3) & 15]
    g = b[102:128]
    v += list(g[0:8]) + [g[8] & 31, g[9] & 7, (g[9] >> 3) & 1, g[10], g[11], g[12], g[13], g[14] & 1, (g[14] >> 1) & 7, (g[14] >> 4) & 7, g[15]] + list(g[16:26])
    return v
def voices(folder):
    for fn in sorted(os.listdir(folder)):
        raw = open(os.path.join(folder, fn), "rb").read()
        if len(raw) != 4104 or raw[0] != 0xF0 or raw[3] != 9: continue
        for i in range(32):
            b = raw[6 + i * 128:6 + (i + 1) * 128]; v = unpack(b)
            if len(v) != 155 or any(x > 127 for x in v): continue
            yield fn, i, bytes(v[145:155]).decode("ascii", "replace").strip(), v
def work(args):
    role, refdir, items, quick = args
    refs = F.load_refs(refdir, F.ROLES[role]["ref"])
    if quick: refs = [sorted(refs, key=lambda r: (abs(r["vel"] - 100), r["note"]))[len(refs) // 2 if len(refs) < 3 else 0]]
    r = F.Renderer(); out = []
    for it in items:
        try: s = F.score(r, it[3], refs, F.ROLES[role]["ref"])
        except Exception: s = 1e9
        out.append((s, it[0], it[1], it[2], it[3]))
    return out
def main():
    folder, refdir, outp = sys.argv[1:4]; roles = sys.argv[4:]
    allv = [v for v in voices(folder)]; print(len(allv), "voices", file=sys.stderr)
    cur = json.load(open(os.path.join(HERE, "../../firmware/gen/cj_fm6_patches.json")))
    res = {}
    with Pool(8) as pool:
        for role in roles:
            chunks = [allv[i::32] for i in range(32)]
            first = sorted(sum(pool.map(work, [(role, refdir, c, True) for c in chunks]), []), key=lambda x: x[0])[:30]
            full = sorted(work((role, refdir, [(f[1], f[2], f[3], f[4]) for f in first], False)), key=lambda x: x[0])
            now = work((role, refdir, [("now", 0, role, cur[role]["voice"])], False))[0][0] if role in cur and "voice" in cur[role] else None
            res[role] = dict(now=now, best=[dict(score=round(s, 2), bank=b, n=i, name=nm, voice=v) for s, b, i, nm, v in full[:5]])
            print(f"{role:11s} now {now if now is None else round(now, 2)}  best: " + "; ".join(f"{s:.2f} {nm!r} ({b} #{i + 1})" for s, b, i, nm, v in full[:4]), flush=True)
    json.dump(res, open(outp, "w"))
if __name__ == "__main__": main()
