#!/usr/bin/env python3
"""Compare crystal-analyze (C) output with the Python pipeline's.

usage: compare.py PY_DIR C_DIR
  PY_DIR: build/analysis/NAME (analysis.json, mood.json, music.txt, htdemucs/track/*.wav)
  C_DIR:  directory with the engine's analysis.json, music.txt and (optionally) *.f32 stems
"""
import json
import pathlib
import sys

import numpy as np


def f_measure(ref, est, tol=0.07):
    ref, est = np.asarray(ref), np.asarray(est)
    if not len(ref) or not len(est):
        return 0.0, 0, 0
    used, hits = set(), 0
    for t in est:
        j = int(np.argmin(np.abs(ref - t)))
        if abs(ref[j] - t) <= tol and j not in used:
            used.add(j)
            hits += 1
    p, r = hits / len(est), hits / len(ref)
    return (2 * p * r / (p + r) if p + r else 0.0), hits, len(ref)


def music(path):
    c, ev = [], {"k": [], "h": [], "d": [], "l": []}
    for line in open(path):
        f = line.split()
        if f[0] == "c":
            c.append([float(x) for x in f[1:]])
        elif f[0] in ev:
            ev[f[0]].append([float(x) for x in f[1:]])
    return np.array(c), {k: np.array(v) for k, v in ev.items()}


py, cc = map(pathlib.Path, sys.argv[1:3])
pa, ca = json.load(open(py / "analysis.json")), json.load(open(cc / "analysis.json"))
print(f"== {py.name}")
for key in ("beats", "downbeats"):
    f, h, n = f_measure(pa[key], ca[key])
    print(f"{key:10s} F={f:.3f} ({h}/{n} reference matched; C has {len(ca[key])})")
print(f"bpm        python {pa['bpm']:.1f}  C {ca['bpm']:.1f}")

stems_dir = py / "htdemucs" / "track"
if (cc / "drums.f32").exists() and stems_dir.exists():
    import soundfile as sf
    for name in ("drums", "bass", "other", "vocals"):
        ref, _ = sf.read(stems_dir / f"{name}.wav", dtype="float32")
        ref = ref.mean(axis=1)
        est = np.fromfile(cc / f"{name}.f32", dtype=np.float32)
        m = min(len(ref), len(est))
        ref, est = ref[:m], est[:m]
        snr = 10 * np.log10(np.sum(ref ** 2) / max(np.sum((ref - est) ** 2), 1e-12))
        print(f"stem {name:7s} corr {np.corrcoef(ref, est)[0, 1]:.4f}  SNR {snr:5.1f} dB")

pm = json.load(open(py / "mood.json"))
for key in ("relaxed", "aggressive"):
    a, b = np.array(pm[key]), np.array(ca["mood"][key])
    m = min(len(a), len(b))
    print(f"mood {key:10s} MAE {np.abs(a[:m] - b[:m]).mean():.3f}  median python {np.median(a):.2f} C {np.median(b):.2f}"
          f"  ({len(a)} vs {len(b)} patches)")

pc, pe = music(py / "music.txt")
ccv, ce = music(cc / "music.txt")
names = ["energy", "tension", "drive", "density", "brightness", "bass", "vocals", "intensity"]
m = min(len(pc), len(ccv))
for i, nme in enumerate(names):
    a, b = pc[:m, i], ccv[:m, i]
    corr = np.corrcoef(a, b)[0, 1] if a.std() > 0 and b.std() > 0 else float("nan")
    print(f"curve {nme:10s} MAE {np.abs(a - b).mean():.3f}  corr {corr:.3f}")
for key, label in (("k", "kicks"), ("h", "hats")):
    f, h, n = f_measure(pe[key][:, 0], ce[key][:, 0], 0.03)
    print(f"{label:10s} F={f:.3f} ({h}/{n} matched within 30 ms; C has {len(ce[key])})")
print("drops      python", pe["d"].ravel().round(1).tolist(), " C", ce["d"].ravel().round(1).tolist())
print("lifts      python", pe["l"].ravel().round(1).tolist(), " C", ce["l"].ravel().round(1).tolist())
ps = [(s["label"], round(s["start"], 1)) for s in pa["sections"]]
cs = [(s["label"], round(s["start"], 1)) for s in ca["sections"]]
print("sections   python", ps)
print("           C     ", cs)
