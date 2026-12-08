#!/usr/bin/env python3
"""One-time export of the analysis models to OpenVINO IR for the C engine.

  beat_this.xml   Beat This! final0: log-mel [1, 1500, 128] -> beat, downbeat logits [1, 1500]
  htdemucs.xml    Demucs htdemucs core with STFT/iSTFT and input normalization
                  removed (both done in C, which keeps FP16 inference in range):
                  mix [1, 2, 343980], spec (complex-as-channels) [1, 4, 2048, 336],
                  each normalized to zero mean, unit std
                  -> spectral branch [1, 4, 4, 2048, 336], time branch [1, 4, 2, 343980],
                  both still normalized
  musicnn.xml     Essentia MusiCNN (MSD) embeddings: mel [N, 187, 96] -> [N, 200]
  mood_relaxed.xml, mood_aggressive.xml   heads: [N, 200] -> softmax [N, 2]
  crepe_full.xml, crepe_tiny.xml   torchcrepe (Kim et al. 2018): normalized 1024-sample
                  frames at 16 kHz [512, 1024] -> pitch bin probabilities [512, 360]

Also writes reference inputs/outputs (*.ref.npz) used by the engine's tests.

usage: export_models.py OUT_DIR
"""
import math
import pathlib
import sys

import numpy as np
import openvino as ov
import torch

out = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else "models")
out.mkdir(parents=True, exist_ok=True)
essentia_models = pathlib.Path(__file__).resolve().parents[6] / "tools/analysis/models"
torch.manual_seed(0)
# The fused attention fast path has no ONNX/OpenVINO equivalent.
torch.backends.mha.set_fastpath_enabled(False)


def save(model, name):
    ov.save_model(model, out / f"{name}.xml", compress_to_fp16=False)
    print("wrote", out / f"{name}.xml")


# ---------------------------------------------------------------- Beat This!
from beat_this.inference import load_model

bt = load_model("final0", "cpu")
spect = torch.randn(1, 1500, 128).abs()


class BeatThisCore(torch.nn.Module):
    def __init__(self, m):
        super().__init__()
        self.m = m

    def forward(self, x):
        y = self.m(x)
        return y["beat"], y["downbeat"]


core = BeatThisCore(bt).eval()
with torch.no_grad():
    ref_beat, ref_down = core(spect)
    m = ov.convert_model(core, example_input=(spect,), input=[ov.PartialShape([1, 1500, 128])])
save(m, "beat_this")
np.savez(out / "beat_this.ref.npz", spect=spect.numpy(), beat=ref_beat.numpy(), downbeat=ref_down.numpy())

# ---------------------------------------------------------------- Demucs
from demucs.pretrained import get_model
from demucs.htdemucs import HTDemucs

bag = get_model("htdemucs")
dm = bag.models[0].eval()
assert isinstance(dm, HTDemucs) and dm.cac
L = int(dm.segment * dm.samplerate)
T = math.ceil(L / dm.hop_length)


def core_forward(self, xt, x):
    """HTDemucs.forward between input normalization and output denormalization,
    stopping before the spectral mask / iSTFT. `x` is the normalized
    complex-as-channels STFT of the mix (HTDemucs._magnitude(HTDemucs._spec(mix))),
    `xt` the normalized mix itself."""
    B, C, Fq, Tn = x.shape
    saved, saved_t, lengths, lengths_t = [], [], [], []
    for idx, encode in enumerate(self.encoder):
        lengths.append(x.shape[-1])
        inject = None
        if idx < len(self.tencoder):
            lengths_t.append(xt.shape[-1])
            tenc = self.tencoder[idx]
            xt = tenc(xt)
            if not tenc.empty:
                saved_t.append(xt)
            else:
                inject = xt
        x = encode(x, inject)
        if idx == 0 and self.freq_emb is not None:
            frs = torch.arange(x.shape[-2], device=x.device)
            emb = self.freq_emb(frs).t()[None, :, :, None].expand_as(x)
            x = x + self.freq_emb_scale * emb
        saved.append(x)
    if self.crosstransformer:
        if self.bottom_channels:
            b, c, f, t = x.shape
            x = x.reshape(b, c, f * t)
            x = self.channel_upsampler(x)
            x = x.reshape(b, -1, f, t)
            xt = self.channel_upsampler_t(xt)
        x, xt = self.crosstransformer(x, xt)
        if self.bottom_channels:
            x = x.reshape(b, x.shape[1], f * t)
            x = self.channel_downsampler(x)
            x = x.reshape(b, -1, f, t)
            xt = self.channel_downsampler_t(xt)
    for idx, decode in enumerate(self.decoder):
        skip = saved.pop(-1)
        x, pre = decode(x, skip, lengths.pop(-1))
        offset = self.depth - len(self.tdecoder)
        if idx >= offset:
            tdec = self.tdecoder[idx - offset]
            length_t = lengths_t.pop(-1)
            if tdec.empty:
                pre = pre[:, :, 0]
                xt, _ = tdec(pre, None, length_t)
            else:
                skip = saved_t.pop(-1)
                xt, _ = tdec(xt, skip, length_t)
    S = len(self.sources)
    return x.view(B, S, -1, Fq, Tn), xt.view(B, S, -1, L)


class DemucsCore(torch.nn.Module):
    def __init__(self, m):
        super().__init__()
        self.m = m

    def forward(self, xt, x):
        return core_forward(self.m, xt, x)


mix = torch.randn(1, 2, L) * 0.1
with torch.no_grad():
    spec = dm._magnitude(dm._spec(mix))
    assert spec.shape == (1, 4, 2048, T), spec.shape
    dcore = DemucsCore(dm).eval()
    mean, std = spec.mean(), spec.std()
    meant, stdt = mix.mean(), mix.std()
    nx, nxt = (spec - mean) / (1e-5 + std), (mix - meant) / (1e-5 + stdt)
    ref_x, ref_xt = dcore(nxt, nx)
    full = dm(mix)  # the unmodified model, to check the split is exact
    split = dm._ispec(dm._mask(None, ref_x * std + mean), L) + ref_xt * stdt + meant
    print("demucs core vs full model max |diff|:", float((full - split).abs().max()))
    m = ov.convert_model(dcore, example_input=(nxt, nx),
                         input=[ov.PartialShape([1, 2, L]), ov.PartialShape([1, 4, 2048, T])])
save(m, "htdemucs")
np.savez(out / "htdemucs.ref.npz", mix=mix.numpy(), spec=spec.numpy(), nmix=nxt.numpy(), nspec=nx.numpy(),
         x=ref_x.numpy(), xt=ref_xt.numpy(),
         full=full.numpy(), sources=np.array(dm.sources), segment=L)

# ---------------------------------------------------------------- MusiCNN + mood heads
# The frozen graph also exposes the tagger and the training flag; keep just
# the 200-d embedding used by the mood heads.
full = ov.convert_model(essentia_models / "msd-musicnn-1.pb", input=[("model/Placeholder:0", [-1, 187, 96])])
ops = {op.get_friendly_name(): op for op in full.get_ops()}
params = [p for p in full.get_parameters() if p.get_friendly_name() == "model/Placeholder:0"]
save(ov.Model([ops["model/dense/BiasAdd"].output(0)], params, "musicnn"), "musicnn")
for head in ("mood_relaxed", "mood_aggressive"):
    save(ov.convert_model(essentia_models / f"{head}-msd-musicnn-1.pb"), head)

# ---------------------------------------------------------------- CREPE pitch (vocal melody)
import torchcrepe

for capacity in ("full", "tiny"):
    torchcrepe.load.model("cpu", capacity)
    crepe = torchcrepe.infer.model.eval()
    frames = torch.randn(512, 1024)
    with torch.no_grad():
        ref = crepe(frames)
        m = ov.convert_model(crepe, example_input=(frames,), input=[ov.PartialShape([512, 1024])])
    save(m, f"crepe_{capacity}")
    np.savez(out / f"crepe_{capacity}.ref.npz", frames=frames.numpy(), probs=ref.numpy())
