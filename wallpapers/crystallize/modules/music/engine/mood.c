/* Essentia MusiCNN (Pons & Serra 2019, MSD) embeddings and the
 * mood_relaxed / mood_aggressive classifiers, mirroring
 * MonoLoader(16 kHz, resampleQuality=4) >> TensorflowPredictMusiCNN. */
#include "stages.h"
#include "dsp.h"
#include "ovrt.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SR 16000
#define FRAME 512
#define HOP 256
#define BANDS 96
#define PATCH 187
#define PATCH_HOP 93

/* libsamplerate SRC_LINEAR (Essentia resampleQuality 4) */
static float *resample_linear(const float *x, size_t n, int from, size_t *out_n)
{
    double ratio = (double)SR / from;
    size_t m = (size_t)floor(n * ratio);
    float *y = malloc(sizeof(float) * (m + 1));
    for (size_t k = 0; k < m; ++k) {
        double pos = k / ratio;
        size_t i = (size_t)pos;
        double f = pos - i;
        float a = x[i], b = i + 1 < n ? x[i + 1] : x[i];
        y[k] = (float)(a + (b - a) * f);
    }
    *out_n = m;
    return y;
}

static bool run_net(const char *models, const char *name, const char *device, float *in, int64_t n, int64_t width,
                    float *out, int64_t out_width)
{
    char xml[1024];
    snprintf(xml, sizeof(xml), "%s/%s.xml", models, name);
    struct net net;
    if (!net_load(&net, xml, device, "f32", 1, 2, 0)) return false;
    int64_t din3[3] = {n, PATCH, BANDS}, din2[2] = {n, width}, dout[2] = {n, out_width};
    bool ok = (width == 0 ? net_set_input(&net, 0, 0, in, 3, din3) : net_set_input(&net, 0, 0, in, 2, din2)) &&
              net_set_output(&net, 0, 0, out, 2, dout) && net_run(&net, 0);
    net_free(&net);
    return ok;
}

bool mood_run(const char *models, const char *device, const float *mono, size_t n, int sr, struct mood *out)
{
    *out = (struct mood){0};
    size_t m;
    float *y = resample_linear(mono, n, sr, &m);
    /* FrameCutter(512, 256, startFromZero=false): frames centered on k * 256 */
    int frames = (int)((m + HOP + HOP - 1) / HOP);
    float window[FRAME], buf[FRAME], spec[FRAME / 2 + 1];
    hann_symmetric(window, FRAME);
    float *fb = mel_essentia_unit_tri(SR, FRAME, BANDS, 0, SR / 2.0);
    float *mel = malloc(sizeof(float) * (size_t)frames * BANDS);
    for (int t = 0; t < frames; ++t) {
        long start = (long)t * HOP - FRAME / 2;
        for (int i = 0; i < FRAME; ++i) {
            long j = start + i;
            buf[i] = (j >= 0 && j < (long)m ? y[j] : 0) * window[i];
        }
        fft_mag(buf, FRAME, spec, true); /* MelBands(type="power") squares the magnitude */
        for (int b = 0; b < BANDS; ++b) {
            const float *w = fb + (size_t)b * (FRAME / 2 + 1);
            float acc = 0;
            for (int k = 0; k <= FRAME / 2; ++k) acc += spec[k] * w[k];
            mel[(size_t)t * BANDS + b] = log10f(10000 * acc + 1);
        }
    }
    free(y);
    free(fb);
    int patches = frames >= PATCH ? (frames - PATCH) / PATCH_HOP + 1 : 0;
    if (!patches) { free(mel); return false; }
    float *in = malloc(sizeof(float) * (size_t)patches * PATCH * BANDS);
    for (int p = 0; p < patches; ++p)
        memcpy(in + (size_t)p * PATCH * BANDS, mel + (size_t)p * PATCH_HOP * BANDS, sizeof(float) * PATCH * BANDS);
    free(mel);
    float *emb = malloc(sizeof(float) * patches * 200), *relaxed = malloc(sizeof(float) * patches * 2),
          *aggressive = malloc(sizeof(float) * patches * 2);
    bool ok = run_net(models, "musicnn", device, in, patches, 0, emb, 200) &&
              run_net(models, "mood_relaxed", device, emb, patches, 200, relaxed, 2) &&
              run_net(models, "mood_aggressive", device, emb, patches, 200, aggressive, 2);
    free(in);
    free(emb);
    if (ok) {
        out->n = patches;
        out->t = malloc(sizeof(double) * patches);
        out->relaxed = malloc(sizeof(float) * patches);
        out->aggressive = malloc(sizeof(float) * patches);
        for (int p = 0; p < patches; ++p) {
            out->t[p] = p * (double)HOP * PATCH_HOP / SR + 1.5;
            out->relaxed[p] = relaxed[p * 2 + 1];      /* classes: non_relaxed, relaxed */
            out->aggressive[p] = aggressive[p * 2];    /* classes: aggressive, not_aggressive */
        }
    }
    free(relaxed);
    free(aggressive);
    return ok;
}
