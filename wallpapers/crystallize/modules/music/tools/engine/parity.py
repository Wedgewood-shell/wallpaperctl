#!/usr/bin/env python3
"""Separate the C port's error from the reference's own randomness.

1. Demucs: Python htdemucs with shifts=0 (the C engine's setting) vs C stems.
2. Features: the Python feature code run on the C stems vs the C kicks/curves.

usage: parity.py PY_DIR C_DIR
"""
import pathlib
import sys

import numpy as np
import torch

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / "analysis"))
import analyze as A  # noqa: E402

py, cc = map(pathlib.Path, sys.argv[1:3])
names = ("drums", "bass", "other", "vocals")
c_stems = {k: np.fromfile(cc / f"{k}.f32", dtype=np.float32) for k in names}

# 1. Demucs without random shifts
from demucs.api import Separator  # noqa: E402

sep = Separator("htdemucs", shifts=0, device="cpu", progress=False)
wav = A.librosa.load(py / "track.wav", sr=44100, mono=False)[0]
_, res = sep.separate_tensor(torch.from_numpy(wav))
for k in names:
    s = res[k].numpy()
    s = s / max(1.01 * np.abs(s).max(), 1)
    ref = s.mean(0)
    est = c_stems[k][: len(ref)]
    ref = ref[: len(est)]
    snr = 10 * np.log10(np.sum(ref ** 2) / max(np.sum((ref - est) ** 2), 1e-20))
    print(f"demucs shifts=0 vs C  {k:7s} SNR {snr:6.1f} dB")

# 2. Python kick detection on the C stems
mix = A.librosa.load(py / "track.wav", sr=44100, mono=True)[0]
n = int(np.ceil(len(mix) / A.HOP)) + 1
kick_sig = A.band(c_stems["drums"], 0, 150)
kick_env = A.fit(A.librosa.onset.onset_strength(y=kick_sig, sr=A.SR, hop_length=A.HOP, n_mels=32, fmax=300,
                                                aggregate=np.median), n)
peaks, _ = A.sig.find_peaks(kick_env, height=np.percentile(kick_env, 75), distance=20,
                            prominence=np.percentile(kick_env, 60))
ck = np.array([[float(x) for x in l.split()[1:]] for l in open(cc / "music.txt") if l.startswith("k ")])
pk = peaks / A.FPS
same = len(pk) == len(ck) and np.allclose(pk, ck[:, 0], atol=0.0051)
print(f"python features on C stems: {len(pk)} kicks; C engine: {len(ck)}; identical times: {same}")
if not same:
    common = len(set(np.round(pk, 2)) & set(np.round(ck[:, 0], 2)))
    print(f"  {common} kick times in common")
