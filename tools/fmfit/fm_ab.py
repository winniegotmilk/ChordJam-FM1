#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Chord Jam FM-1: an A/B of the FM6 patches for the ear: per role, the reference note, Felucca's factory patch,
the fitted one (each at the same notes, levelled to the same loudness), with a little gap between.

    python tools/fmfit/fm_ab.py REFS_DIR PICKED.json OUT.wav [ROLE ...]
"""
import json, os, sys, wave
import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fm_fit as F  # noqa: E402

SR = 44100


def lev(x, target=0.12):
    r = np.sqrt(np.mean(x ** 2)) + 1e-9
    return x * (target * 32767 / r)


def main():
    refdir, picked, out = sys.argv[1:4]
    best = json.load(open(picked))
    roles = sys.argv[4:] or list(best)
    r = F.Renderer()
    parts = []
    gap = np.zeros(int(0.25 * SR))
    for role in roles:
        x = best[role]
        refs = F.load_refs(refdir, x["ref"])
        for R in refs[:2]:                      # two of the reference's notes
            n = len(R["x"])
            hold = F.hold_of(x["ref"], n)
            old = r.render(F.SEEDS[x["seed"]], R["note"], R["vel"], hold, n)
            new = r.render(x["voice"], R["note"], R["vel"], hold, n)
            for y in (R["x"], old, new):
                parts += [lev(y), gap]
        parts.append(np.zeros(int(0.6 * SR)))
    y = np.concatenate(parts)
    y = np.clip(y, -32767, 32767).astype(np.int16)
    w = wave.open(out, "wb")
    w.setnchannels(1); w.setsampwidth(2); w.setframerate(SR)
    w.writeframes(y.tobytes())
    w.close()
    print(out, f"{len(y) / SR:.1f} s: per role and note: the reference, Felucca's patch, the fitted patch")


if __name__ == "__main__":
    main()
