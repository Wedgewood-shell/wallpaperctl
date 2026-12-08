#!/usr/bin/env python3
"""Absolute mood curves with Essentia's pretrained models (MTG, CC BY-NC-SA 4.0).

MusiCNN (MSD) embeddings every ~1.5 s feed three heads:
  * DEAM arousal/valence regression (1..9)
  * mood_relaxed and mood_aggressive classifiers (probabilities)

Unlike the loudness-based curves, these are comparable across songs: a ballad's
chorus scores lower arousal than an EDM drop.

usage: mood.py TRACK.wav OUT.json
"""
import json
import pathlib
import sys

import numpy as np
from essentia.standard import MonoLoader, TensorflowPredict2D, TensorflowPredictMusiCNN

# Keep existing downloaded weights at the collection root.
MODELS = pathlib.Path(__file__).resolve().parents[6] / "tools/analysis/models"
HOP_S = 256 * 93 / 16000  # MusiCNN patch hop: 1.488 s


def heads(path):
    audio = MonoLoader(filename=str(path), sampleRate=16000, resampleQuality=4)()
    emb = TensorflowPredictMusiCNN(graphFilename=str(MODELS / "msd-musicnn-1.pb"),
                                   output="model/dense/BiasAdd")(audio)
    av = TensorflowPredict2D(graphFilename=str(MODELS / "deam-msd-musicnn-2.pb"),
                             output="model/Identity")(emb)
    relaxed = TensorflowPredict2D(graphFilename=str(MODELS / "mood_relaxed-msd-musicnn-1.pb"),
                                  output="model/Softmax")(emb)[:, 1]
    aggressive = TensorflowPredict2D(graphFilename=str(MODELS / "mood_aggressive-msd-musicnn-1.pb"),
                                     output="model/Softmax")(emb)[:, 0]
    # Patch i covers ~[i * hop, i * hop + 3 s]; time-stamp patches at their centres.
    t = np.arange(len(emb)) * HOP_S + 1.5
    return dict(t=t.round(3).tolist(), valence=av[:, 0].round(3).tolist(), arousal=av[:, 1].round(3).tolist(),
                relaxed=relaxed.round(3).tolist(), aggressive=aggressive.round(3).tolist())


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    r = heads(sys.argv[1])
    pathlib.Path(sys.argv[2]).write_text(json.dumps(r))
    a = np.array(r["arousal"])
    print(f"{pathlib.Path(sys.argv[1]).parent.name}: arousal median {np.median(a):.2f}, p90 {np.percentile(a, 90):.2f}, "
          f"relaxed {np.median(r['relaxed']):.2f}, aggressive {np.median(r['aggressive']):.2f}")
