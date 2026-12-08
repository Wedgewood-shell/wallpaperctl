#!/usr/bin/env python3
"""Check exported models against PyTorch references and time them per device."""
import pathlib
import sys
import time

import numpy as np
import openvino as ov

d = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else "models")
core = ov.Core()
core.set_property({"CACHE_DIR": str(d / "cache")})
devices = sys.argv[2].split(",") if len(sys.argv) > 2 else core.available_devices


def bench(name, inputs, refs, precision):
    for dev in devices:
        cfg = {"INFERENCE_PRECISION_HINT": precision} if dev != "NPU" else {}
        try:
            t0 = time.perf_counter()
            cm = core.compile_model(d / f"{name}.xml", dev, cfg)
            t1 = time.perf_counter()
            req = cm.create_infer_request()
            req.infer(inputs)
            t2 = time.perf_counter()
            n = 3
            for _ in range(n):
                res = req.infer(inputs)
            t3 = time.perf_counter()
            errs = []
            for i, ref in enumerate(refs):
                o = res[cm.outputs[i]]
                errs.append(float(np.abs(o - ref).max() / (np.abs(ref).max() + 1e-12)))
            print(f"{name:9s} {dev:4s} {precision:4s} compile {t1 - t0:6.2f}s first {t2 - t1:6.3f}s "
                  f"steady {(t3 - t2) / n * 1000:8.1f} ms  rel.err " + " ".join(f"{e:.1e}" for e in errs), flush=True)
        except Exception as e:
            print(f"{name:9s} {dev:4s} failed: {str(e).splitlines()[0][:150]}", flush=True)


if "demucs-only" not in sys.argv:
    r = np.load(d / "beat_this.ref.npz")
    for p in ("f32", "f16"):
        bench("beat_this", [r["spect"]], [r["beat"], r["downbeat"]], p)
r = np.load(d / "htdemucs.ref.npz")
for p in ("f32", "f16"):
    bench("htdemucs", [r["nmix"], r["nspec"]], [r["x"], r["xt"]], p)
