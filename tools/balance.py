#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Chord Jam FM-1: the loudness and the tonal balance of WAVs, in octave bands (for comparing two mixes).
    python tools/balance.py A.wav [B.wav ...]      (needs numpy)"""
import sys, wave
import numpy as np
E = [0, 60, 120, 250, 500, 1000, 2000, 4000, 8000, 22050]
print(f"{'':28s} {'RMS':>6s} {'crest':>5s}  " + " ".join(f"{('<' + str(E[i + 1])):>6s}" for i in range(len(E) - 1)))
for p in sys.argv[1:]:
    w = wave.open(p)
    x = np.frombuffer(w.readframes(w.getnframes()), dtype=np.int16).astype(float)
    if w.getnchannels() == 2:
        x = x.reshape(-1, 2).mean(1)
    sr = w.getframerate()
    n = 1 << 15
    S = np.zeros(n // 2 + 1)
    for i in range(0, len(x) - n, n):
        S += np.abs(np.fft.rfft(x[i:i + n] * np.hanning(n))) ** 2
    f = np.fft.rfftfreq(n, 1 / sr)
    tot = S.sum()
    rms = np.sqrt((x ** 2).mean())
    b = [10 * np.log10(S[(f >= E[i]) & (f < E[i + 1])].sum() / tot + 1e-12) for i in range(len(E) - 1)]
    print(f"{p.split('/')[-1]:28s} {20 * np.log10(rms / 32768):6.1f} {20 * np.log10(np.abs(x).max() / rms):5.1f}  " + " ".join(f"{v:6.1f}" for v in b))
