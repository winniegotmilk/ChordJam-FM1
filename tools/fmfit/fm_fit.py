#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Chord Jam FM-1: fit FM6 patches to reference notes (sampled instruments of GeneralUser GS, rendered by SpessaSynth).

    python tools/fmfit/fm_fit.py REFS_DIR OUT.json [ROLE ...] [--evals N] [--seed S]

Every candidate is rendered by build/fm6_cli (Felucca's fm6_core.c, the firmware's host loop) at the reference's
notes and velocities; both are compared frame by frame on a 1/6-octave spectrum in dB (brightness, its movement, the
attack and decay, the velocity response); one gain offset is free. A (1+8) evolution strategy from Felucca's own
patch for the role (and a few variants) mutates ratios, levels, envelopes, velocity and rate scaling, feedback and
detune, and keeps what fits better. Needs numpy.
"""
import copy, json, math, os, random, struct, subprocess, sys, wave
from multiprocessing import Pool
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import gen_fm6_patches as G  # noqa: E402

SR = 44100
FR, HOP = 1024, 512
EDGES = 55.0 * 2 ** (np.arange(0, 49) / 6.0)          # 55 Hz .. ~14 kHz, 1/6 octave
BINF = np.fft.rfftfreq(FR, 1 / SR)
BANDS = [(np.searchsorted(BINF, EDGES[i]), max(np.searchsorted(BINF, EDGES[i + 1]), np.searchsorted(BINF, EDGES[i]) + 1))
         for i in range(len(EDGES) - 1)]
WIN = np.hanning(FR)

# the roles: the reference, the seed (Felucca's factory patch), what the search may touch
ROLES = {
    "ep_tine": dict(ref="ep_tine", seed="TINE EP"), "ep_fm": dict(ref="ep_fm", seed="TINE EP"),
    "clav": dict(ref="clav", seed="PLUCK"), "vibes": dict(ref="vibes", seed="BELL"),
    "marimba": dict(ref="marimba", seed="MARIMBA"), "organ": dict(ref="organ", seed="ORGAN"),
    "nylon": dict(ref="nylon", seed="PLUCK"), "steel": dict(ref="steel", seed="PLUCK"),
    "bass_finger": dict(ref="bass_finger", seed="FM BASS"), "bass_synth": dict(ref="bass_synth", seed="FM BASS"),
    "strings": dict(ref="strings", seed="PAD"), "brass": dict(ref="brass", seed="BRASS"),
    "flute": dict(ref="flute", seed="PAD"), "pad_warm": dict(ref="pad_warm", seed="PAD"),
    "choir": dict(ref="choir", seed="PAD"), "bell": dict(ref="bell", seed="BELL"),
    "piano": dict(ref="piano", seed="TINE EP"), "gtr_clean": dict(ref="gtr_clean", seed="PLUCK"),
    "gtr_drive": dict(ref="gtr_drive", seed="BRASS"), "gtr_mute": dict(ref="gtr_mute", seed="PLUCK"),
    "trumpet": dict(ref="trumpet", seed="BRASS"), "sax": dict(ref="sax", seed="BRASS"),
    "harp": dict(ref="harp", seed="PLUCK"), "bass_acoustic": dict(ref="bass_acoustic", seed="FM BASS"),
}
SEEDS = {name: v for name, v in G.PATCHES}
FREE = {"vibes", "marimba", "bell"}       # tuned percussion: inharmonic partials allowed
HALF = {"organ"}                          # may sound an octave down too (a 16' drawbar)


def harmonic(ops, role):
    """pitched roles: whole ratios of 1 and up (no fine ratio: no inharmonic partials, no sub-octave)"""
    if role in FREE:
        return ops
    for o in ops[:6]:
        if o["mode"] == 0:
            o["ff"] = 0
            if o["fc"] == 0 and role not in HALF:
                o["fc"] = 1
    return ops
COARSE = [0, 1, 1, 1, 2, 2, 3, 4, 5, 6, 7, 8, 9, 11, 14]   # (weighted to the low ratios)


def load_wav(path):
    w = wave.open(path)
    n, ch = w.getnframes(), w.getnchannels()
    d = np.frombuffer(w.readframes(n), dtype=np.int16 if w.getsampwidth() == 2 else np.int32).astype(np.float64)
    if w.getsampwidth() == 4:
        d /= 65536.0
    return d.reshape(-1, ch).mean(axis=1) if ch > 1 else d


def features(x):
    """frames x bands, dB"""
    if len(x) < FR:
        x = np.pad(x, (0, FR - len(x)))
    nf = 1 + (len(x) - FR) // HOP
    idx = np.arange(FR)[None, :] + HOP * np.arange(nf)[:, None]
    sp = np.abs(np.fft.rfft(x[idx] * WIN, axis=1)) ** 2
    e = np.stack([sp[:, a:b].sum(axis=1) for a, b in BANDS], axis=1)
    return 10 * np.log10(e + 1e-3)


class Renderer:
    def __init__(self):
        self.p = subprocess.Popen([os.path.join(ROOT, "build", "fm6_cli")], stdin=subprocess.PIPE, stdout=subprocess.PIPE)

    def render(self, v, note, vel, hold, total):
        line = "".join(f"{b:02x}" for b in v) + f" {note} {vel} {hold} {total}\n"
        self.p.stdin.write(line.encode())
        self.p.stdin.flush()
        raw = self.p.stdout.read(total * 2)
        return np.frombuffer(raw, dtype=np.int16).astype(np.float64)


def load_refs(refdir, ref):
    out = []
    for fn in sorted(os.listdir(refdir)):
        if fn.startswith(ref + "_") and fn.endswith(".wav") and fn[len(ref) + 1:-4].replace("_", "").isdigit():
            note, vel = map(int, fn[len(ref) + 1:-4].split("_"))
            x = load_wav(os.path.join(refdir, fn))
            out.append(dict(note=note, vel=vel, x=x, f=features(x)))
    return out


def hold_of(role_ref, total):
    spec = {"clav": 0.8, "marimba": 0.8, "bass_finger": 0.9, "bass_synth": 0.9, "organ": 1.0, "brass": 1.0,
            "flute": 1.0, "bell": 1.0, "strings": 1.5, "choir": 1.5, "pad_warm": 2.0, "gtr_clean": 1.0, "gtr_drive": 1.0,
            "gtr_mute": 0.5, "trumpet": 1.0, "sax": 1.0, "harp": 1.0, "bass_acoustic": 0.9}
    return int(SR * spec.get(role_ref, 1.2))


def score(r, v, refs, role_ref):
    """mean |dB| difference of the spectra over time; the candidate's level is matched FIRST (on the reference's loud
    frames), then both are floored 60 dB under the reference's top: a quiet candidate cannot hide its tail"""
    A, B, W = [], [], []
    for R in refs:
        n = len(R["x"])
        y = r.render(v, R["note"], R["vel"], hold_of(role_ref, n), n)
        if not np.any(y):
            return 1e9
        F = features(y)
        m = min(len(F), len(R["f"]))
        A.append(R["f"][:m]); B.append(F[:m])
    top = max(a.max() for a in A)
    loud = [a > top - 30.0 for a in A]
    d = np.concatenate([(a - b)[l] for a, b, l in zip(A, B, loud)])
    off = float(np.median(d)) if len(d) else 0.0                                # the level match
    tot, wsum = 0.0, 0.0
    for a, b in zip(A, B):
        fl = top - 60.0
        a2, b2 = np.maximum(a, fl), np.maximum(b + off, fl)
        wt = np.clip((a2.max(axis=1) - fl) / 60.0, 0.05, 1.0)[:, None]          # loud frames count more
        wt[: max(3, len(a) // 12)] *= 2.0                                        # and the attack
        wt = np.broadcast_to(wt, a2.shape)
        tot += float(np.sum(np.abs(a2 - b2) * wt)); wsum += float(np.sum(wt))
    return tot / wsum


def mutate(ops, rnd, scale):
    """ops: list of 6 op dicts (OP1..OP6), voice params in ops[6]"""
    o = copy.deepcopy(ops)
    for _ in range(1 + int(rnd.random() * 3 * scale)):
        k = rnd.randrange(6)
        x = o[k]
        what = rnd.random()
        def jit(val, lo, hi, s):
            return int(max(lo, min(hi, round(val + rnd.gauss(0, s * scale)))))
        if what < 0.22: x["ol"] = jit(x["ol"], 0, 99, 8)
        elif what < 0.34: x["fc"] = rnd.choice(COARSE) if rnd.random() < 0.5 else jit(x["fc"], 0, 31, 1)
        elif what < 0.40: x["ff"] = 0 if rnd.random() < 0.5 else jit(x["ff"], 0, 99, 15)
        elif what < 0.62:
            r = list(x["r"]); i = rnd.randrange(4); r[i] = jit(r[i], 0, 99, 10); x["r"] = tuple(r)
        elif what < 0.80:
            l = list(x["l"]); i = rnd.randrange(4); l[i] = jit(l[i], 0, 99, 12); x["l"] = tuple(l)
        elif what < 0.87: x["kvs"] = jit(x["kvs"], 0, 7, 1.5)
        elif what < 0.92: x["rs"] = jit(x["rs"], 0, 7, 1.5)
        elif what < 0.96: x["det"] = jit(x["det"], 0, 14, 2)
        else:
            g = o[6]; g["fb"] = jit(g["fb"], 0, 7, 1.2)
    if rnd.random() < 0.08 * scale:                                              # another algorithm, now and then
        o[6]["alg"] = rnd.choice([1, 2, 3, 5, 5, 5, 7, 9, 11, 14, 16, 17, 18, 19, 22, 25, 32])
    return o


def unpack155(v):
    """155-byte voice -> (6 op dicts OP1..OP6, voice params)"""
    ops = []
    for k in range(6):
        b = v[(5 - k) * 21:(5 - k) * 21 + 21]
        ops.append(dict(r=tuple(b[0:4]), l=tuple(b[4:8]), bp=b[8], ld=b[9], rd=b[10], lc=b[11], rc=b[12], rs=b[13],
                        ams=b[14], kvs=b[15], ol=b[16], mode=b[17], fc=b[18], ff=b[19], det=b[20]))
    g = dict(pr=tuple(v[126:130]), pl=tuple(v[130:134]), alg=v[134] + 1, fb=v[135], oks=v[136], lfs=v[137], lfd=v[138],
             lpmd=v[139], lamd=v[140], lks=v[141], lfw=v[142], lpms=v[143], trnsp=v[144])
    ops.append(g)
    return ops


def build(ops, name):
    g = ops[6]
    return G.voice(name[:10], g["alg"], [G.op(**{k: ops[i][k] for k in ("r", "l", "ol", "fc", "ff", "det", "mode", "kvs",
                                                                             "ams", "rs", "bp", "ld", "rd", "lc", "rc")})
                                          for i in range(6)],
                   fb=g["fb"], oks=g["oks"], pr=g["pr"], pl=g["pl"], lfs=g["lfs"], lfd=g["lfd"], lpmd=g["lpmd"],
                   lamd=g["lamd"], lks=g["lks"], lfw=g["lfw"], lpms=g["lpms"], trnsp=g["trnsp"])


def fit(args):
    role, refdir, evals, seed = args
    R = ROLES[role]
    rnd = random.Random(seed)
    refs = load_refs(refdir, R["ref"])
    r = Renderer()
    start = harmonic(unpack155(SEEDS[R["seed"]]), role)
    best, bs = start, score(r, build(start, role), refs, R["ref"])
    first = bs
    for alt in ("TINE EP", "BELL", "FM BASS", "BRASS", "PAD", "MARIMBA", "ORGAN", "PLUCK"):   # other starts
        c = harmonic(unpack155(SEEDS[alt]), role)
        s = score(r, build(c, role), refs, R["ref"])
        if s < bs:
            best, bs = c, s
    if os.environ.get("DX_SEEDS"):               # more starts: the DX7 voices tools/fmfit/dx_scan.py found closest, and the patch in use
        extra = json.load(open(os.environ["DX_SEEDS"])).get(role, {}).get("best", [])
        cur = json.load(open(os.path.join(ROOT, "firmware", "gen", "cj_fm6_patches.json"))).get(role)
        for vv in [x["voice"] for x in extra] + ([cur["voice"]] if cur else []):
            c = harmonic(unpack155(vv), role)
            s = score(r, build(c, role), refs, R["ref"])
            if s < bs:
                best, bs = c, s
    n, scale, stall = 0, 1.5, 0
    while n < evals:
        improved = False
        for _ in range(8):
            c = harmonic(mutate(best, rnd, scale), role)
            s = score(r, build(c, role), refs, R["ref"])
            n += 1
            if s < bs:
                best, bs, improved = c, s, True
        stall = 0 if improved else stall + 1
        scale = max(0.4, scale * (1.08 if improved else 0.97))
        if stall > 60:                                                         # a jump, from where it stands
            scale, stall = 1.5, 0
    v = build(best, role)
    return role, dict(seed=R["seed"], ref=R["ref"], start=first, score=bs, evals=n, voice=v, packed=G.pack(v))


def main():
    a = sys.argv[1:]
    evals = int(a[a.index("--evals") + 1]) if "--evals" in a else 2000
    seed = int(a[a.index("--seed") + 1]) if "--seed" in a else 7
    a = [x for i, x in enumerate(a) if x not in ("--evals", "--seed") and (i == 0 or a[i - 1] not in ("--evals", "--seed"))]
    refdir, out = a[0], a[1]
    roles = a[2:] or list(ROLES)
    with Pool(min(len(roles), os.cpu_count() or 4)) as p:
        res = dict(p.map(fit, [(ro, refdir, evals, seed + i) for i, ro in enumerate(roles)]))
    old = json.load(open(out)) if os.path.exists(out) else {}
    old.update(res)
    json.dump(old, open(out, "w"), indent=1)
    for ro in roles:
        x = res[ro]
        print(f"{ro:12s} {x['start']:6.2f} dB -> {x['score']:6.2f} dB  ({x['evals']} evals, from {x['seed']})")


if __name__ == "__main__":
    main()
