#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Chord Jam FM-1: the sampled instruments -> firmware/gen/cj_waves.h.
For each instrument, two or three notes of the GeneralUser GS soundfont (rendered by tools/fmfit/render.mjs) give a zone each: the note's real attack, then one real cycle of its sustain, looped. The zone is
resampled so that a cycle is a whole number of samples (the loop is seamless and the player needs no tuning table),
the attack ends on a cycle's edge and fades into the loop over its last cycle, and all of it is stored as 8-bit
mu-law (cj_kit.h's table). What the loop cannot do, the player does: a plucked or struck note fades and darkens at
the rate measured here.
   python3 tools/make_waves.py build/fmrefs > firmware/gen/cj_waves.h        (numpy)"""
import sys, wave, numpy as np
src = sys.argv[1]
MU = 255.0
# role: (notes, attack s, where the loop is taken s, stored rate Hz, ms a struck or plucked note takes to fade by 1/e, 0: it sustains)
INST = [("piano", (48, 60, 72), .045, .30, 22050, 1500), ("gtr_clean", (48, 60, 72), .040, .25, 22050, 900), ("nylon", (48, 60, 72), .040, .25, 22050, 700),
        ("steel", (48, 60, 72), .040, .25, 22050, 1100), ("harp", (48, 60, 72), .035, .25, 22050, 900),
        ("bass_acoustic", (31, 36, 43), .050, .25, 11025, 700), ("bass_finger", (31, 36, 43), .045, .25, 11025, 800),
        ("strings", (60, 72), .090, .60, 22050, 0), ("flute", (60, 72), .070, .50, 22050, 0), ("trumpet", (60, 72), .055, .50, 22050, 0),
        ("sax", (60, 72), .060, .50, 22050, 0), ("brass", (48, 60), .060, .50, 22050, 0)]
def load(role, note):
    import os
    f = next(f"{src}/{role}_{note}_{v}.wav" for v in (90, 112, 64) if os.path.exists(f"{src}/{role}_{note}_{v}.wav"))
    w = wave.open(f); x = np.frombuffer(w.readframes(w.getnframes()), dtype=np.int16).astype(float) / 32768
    if w.getnchannels() == 2: x = x.reshape(-1, 2).mean(1)
    return x
def period(x, f0):                              # the cycle's exact length in samples, by autocorrelation near the note's own
    p0 = 44100 / f0; lo, hi = int(p0 * .94), int(p0 * 1.06) + 2; n = min(len(x), int(p0 * 24))
    seg = x[:n] - x[:n].mean(); ac = np.array([np.dot(seg[:n - l], seg[l:]) / (n - l) for l in range(lo, hi + 1)])
    k = int(np.argmax(ac))
    if 0 < k < len(ac) - 1: d = ac[k - 1] - 2 * ac[k] + ac[k + 1]; k = k + (.5 * (ac[k - 1] - ac[k + 1]) / d if d else 0)
    return lo + k
def resample(x, n):                             # to n samples, band-limited
    X = np.fft.rfft(x); m = n // 2 + 1; Y = np.zeros(m, dtype=complex); k = min(m, len(X)); Y[:k] = X[:k]
    return np.fft.irfft(Y, n) * n / len(x)
LONG = {'strings': 24, 'flute': 20, 'sax': 12, 'trumpet': 12, 'brass': 12}   # cycles in the loop of a blown or bowed sound
data, zones, insts = [], [], []
import glob, os
for role, want, tatt, tloop, rate, struck in INST:
    have = sorted(set(int(os.path.basename(f)[len(role) + 1:].split("_")[0]) for f in glob.glob(f"{src}/{role}_*_*.wav") if os.path.basename(f)[len(role) + 1:].split("_")[0].isdigit()))
    notes = have if len(want) >= 3 else have[-2:] if role != "brass" else have[:2]   # (the reference notes there are: low, middle, high)
    z0 = len(zones)
    for note in notes:
        x = load(role, note); f0 = 440 * 2 ** ((note - 69) / 12)
        on = int(np.nonzero(np.abs(x) > np.abs(x).max() * .02)[0][0]); x = x[max(0, on - 4):]
        env = np.sqrt(np.convolve(x ** 2, np.ones(512) / 512, mode="same")); s0 = int(44100 * tloop)
        while s0 > int(44100 * (tatt + .02)) and env[s0] < env.max() * .3: s0 -= 441   # (a high plucked note has faded by then: the loop is taken while it still sounds)
        tloop = s0 / 44100
        P = period(x[s0:], f0)                   # samples a cycle at 44100
        print(f"{role} {note}: loop at {tloop:.2f} s, cycle {P:.2f} samples (the note's own: {44100 / f0:.2f})", file=sys.stderr)
        N = int(round(rate / (44100 / P)))       # samples a cycle as stored
        natt_c = max(2, int(round(tatt * 44100 / P)))                   # the attack: whole cycles
        a = resample(x[:int(round(natt_c * P))], natt_c * N)
        K = LONG.get(role, 1)
        if K == 1:                               # the loop: one cycle, the mean of 8 (a plucked string's own beating and noise averaged out)
            cyc = np.mean([resample(x[int(round(s0 + i * P)):int(round(s0 + i * P)) + int(round(P)) + 1][:int(round(P))], N) for i in range(8)], axis=0)
        else:                                    # blown and bowed: K cycles as they are, so the breath and the section's shimmer stay; the seam is faded over one cycle
            seg = resample(x[s0:s0 + int(round((K + 1) * P))], (K + 1) * N); w = np.linspace(0, 1, N)
            cyc = seg[:K * N].copy(); cyc[:N] = seg[:N] * w + seg[K * N:(K + 1) * N] * (1 - w)
        # line the loop's phase up with the attack's last cycle, and bring it to that cycle's level
        last = a[-N:]; sh = int(np.argmax([np.dot(np.roll(cyc, k)[:N], last) for k in range(N)])); cyc = np.roll(cyc, sh)
        cyc *= np.sqrt((last ** 2).mean() / max(1e-12, (cyc[:N] ** 2).mean())) if K == 1 else np.sqrt((x[s0 - 2205:s0] ** 2).mean() / max(1e-12, (cyc ** 2).mean())) * 0 + np.sqrt((a[-4 * N:] ** 2).mean() / max(1e-12, (cyc ** 2).mean()))
        fade = np.linspace(0, 1, N); a[-N:] = last * (1 - fade) + cyc[:N] * fade
        y = np.concatenate([a, cyc]); pk = np.abs(y).max(); y /= pk
        tau_ms = 0         # how fast a struck or plucked note fades, ms to 1/e: measured on the reference while it is held (it is let go after a second), the hand-set figure where that is too short to tell
        if struck:
            e1 = int(44100 * .85); r = env[s0] / max(1e-9, env[e1])
            tau_ms = int(min(struck * 2, max(60, (e1 - s0) / 44.1 / np.log(r)))) if r > 1.15 else struck
        q = np.sign(y) * np.log1p(MU * np.abs(y)) / np.log1p(MU)
        b = np.clip(np.round(q * 127), -127, 127).astype(int) + 128
        rms = np.sqrt((y[:len(a)] ** 2).mean())
        zones.append((role, note, sum(len(d) for d in data), len(a), len(cyc), tau_ms, int(round(.18 / rms * 256)), N)); data.append(b)
    insts.append((role, z0, len(zones) - z0, 1 if struck else 0))
total = sum(len(d) for d in data)
print("/* generated by tools/make_waves.py from the GeneralUser GS soundfont (by S. Christian Collins): do not edit */")
print("#ifndef CJ_WAVES_H\n#define CJ_WAVES_H\n#include <stdint.h>\n")
print(f"#define CJ_WAVE_BYTES {total}")
print(f"static const uint8_t CJ_WAVE_PCM[{total}] = {{   /* mu-law (CJ_MULAW) */")
allb = np.concatenate(data)
for i in range(0, total, 32): print("    " + ",".join(str(v) for v in allb[i:i + 32]) + ",")
print("};")
print("typedef struct { uint32_t at; uint16_t natt, nloop, tau, gain; uint8_t root, cyc; } cj_wzone_t;   /* natt: samples of attack; nloop: samples of the loop; cyc: samples a cycle; tau: ms to fade by 1/e (0: it sustains); gain: to an even loudness, << 8 */")
print(f"static const cj_wzone_t CJ_WZONE[{len(zones)}] = {{")
for role, note, at, natt, nl, tau, gain, N in zones: print(f"    {{{at}, {natt}, {nl}, {tau}, {gain}, {note}, {N}}},   /* {role} */")
print("};")
print("enum { " + ", ".join("CJW_" + r.upper() for r, _, _, _ in insts) + ", CJ_NWAVE };")
print("typedef struct { uint8_t z0, nz, struck; } cj_winst_t;")
print("static const cj_winst_t CJ_WINST[CJ_NWAVE] = {" + ", ".join(f"{{{z0}, {nz}, {st}}}" for _, z0, nz, st in insts) + "};")
print("#endif")
print(total, "bytes;", "; ".join(f"{r} {note}: {natt}+{nl}, fades in {tau} ms" for r, note, at, natt, nl, tau, g, N in zones), file=sys.stderr)
