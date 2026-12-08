/* Beat This! (Foscarin, Schlüter, Widmer, ISMIR 2024) inference, mirroring
 * beat_this.inference.File2Beats(dbn=False). */
#include "stages.h"
#include "dsp.h"
#include "ovrt.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SR 22050
#define NFFT 1024
#define HOP 441
#define NMELS 128
#define CHUNK 1500
#define BORDER 6
#define FPS 50.0

static float *log_mel(const float *y, size_t n, int *frames)
{
    /* torchaudio MelSpectrogram(n_fft 1024, hop 441, f 30..11000, 128 slaney
     * mels without area norm, normalized="frame_length", power 1), then
     * log1p(1000 x). torch.stft centers frames with reflect padding. */
    float window[NFFT], *spec;
    hann_periodic(window, NFFT);
    int nf = stft_mag(y, n, NFFT, HOP, window, PAD_REFLECT, false, &spec);
    const float norm = 1.0f / sqrtf(NFFT);
    for (size_t i = 0; i < (size_t)nf * (NFFT / 2 + 1); ++i) spec[i] *= norm;
    float *fb = mel_slaney_torch(SR, NFFT, NMELS, 30, 11000);
    float *mel = malloc(sizeof(float) * (size_t)nf * NMELS);
    apply_filterbank(spec, nf, NFFT / 2 + 1, fb, NMELS, mel);
    for (size_t i = 0; i < (size_t)nf * NMELS; ++i) mel[i] = log1pf(1000 * mel[i]);
    free(spec);
    free(fb);
    *frames = nf;
    return mel;
}

/* Peaks of the logits within +-3 frames that exceed 0 (p > 0.5), with
 * adjacent peaks merged to their mean frame. */
static int pick(const float *logit, int T, double *times)
{
    int n = 0, c = 0;
    double p = 0;
    for (int t = 0; t < T; ++t) {
        float v = logit[t];
        if (v <= 0) continue;
        bool is_max = true;
        for (int k = t - 3; k <= t + 3 && is_max; ++k)
            if (k >= 0 && k < T && logit[k] > v) is_max = false;
        if (!is_max) continue;
        /* deduplicate_peaks(width=1): p is the running mean of the group */
        if (c && t - p <= 1) { ++c; p += (t - p) / c; }
        else {
            if (c) times[n++] = p / FPS;
            p = t;
            c = 1;
        }
    }
    if (c) times[n++] = p / FPS;
    return n;
}

static int cmp_d(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

bool beats_run(const char *models, const char *device, const float *mono, size_t n, int sr, struct beats *out)
{
    *out = (struct beats){0};
    size_t m;
    float *y = resample_mono(mono, n, sr, SR, &m);
    if (!y) return false;
    int T;
    float *spect = log_mel(y, m, &T);
    free(y);

    char xml[1024];
    snprintf(xml, sizeof(xml), "%s/beat_this.xml", models);
    struct net net;
    if (!net_load(&net, xml, device, "f16", 1, 0, 0)) { free(spect); return false; }

    float *beat = malloc(sizeof(float) * T), *down = malloc(sizeof(float) * T);
    for (int i = 0; i < T; ++i) beat[i] = down[i] = -1000;
    /* split_piece(chunk 1500, border 6, avoid_short_end), aggregated with
     * keep_first: earlier chunks win, so run them last. */
    int nchunks = 0, starts[4096];
    for (int s = -BORDER; s < T - BORDER && nchunks < 4096; s += CHUNK - 2 * BORDER) starts[nchunks++] = s;
    if (T > CHUNK - 2 * BORDER) starts[nchunks - 1] = T - (CHUNK - BORDER);
    float *in = malloc(sizeof(float) * CHUNK * NMELS), ob[CHUNK], od[CHUNK];
    int64_t din[3] = {1, CHUNK, NMELS}, dout[2] = {1, CHUNK};
    bool ok = net_set_input(&net, 0, 0, in, 3, din) && net_set_output(&net, 0, 0, ob, 2, dout) &&
              net_set_output(&net, 0, 1, od, 2, dout);
    for (int c = nchunks - 1; ok && c >= 0; --c) {
        int s = starts[c];
        memset(in, 0, sizeof(float) * CHUNK * NMELS);
        for (int t = 0; t < CHUNK; ++t)
            if (s + t >= 0 && s + t < T) memcpy(in + (size_t)t * NMELS, spect + (size_t)(s + t) * NMELS, sizeof(float) * NMELS);
        ok = net_run(&net, 0);
        for (int t = BORDER; ok && t < CHUNK - BORDER; ++t)
            if (s + t >= 0 && s + t < T) { beat[s + t] = ob[t]; down[s + t] = od[t]; }
    }
    net_free(&net);
    free(in);
    free(spect);
    if (ok) {
        out->beats = malloc(sizeof(double) * (T / 2 + 1));
        out->downbeats = malloc(sizeof(double) * (T / 2 + 1));
        out->nbeats = pick(beat, T, out->beats);
        int nd = pick(down, T, out->downbeats);
        /* move each downbeat to the nearest beat, then deduplicate */
        for (int i = 0; i < nd && out->nbeats; ++i) {
            int best = 0;
            for (int j = 1; j < out->nbeats; ++j)
                if (fabs(out->beats[j] - out->downbeats[i]) < fabs(out->beats[best] - out->downbeats[i])) best = j;
            out->downbeats[i] = out->beats[best];
        }
        qsort(out->downbeats, nd, sizeof(double), cmp_d);
        int k = 0;
        for (int i = 0; i < nd; ++i) if (!k || out->downbeats[i] != out->downbeats[k - 1]) out->downbeats[k++] = out->downbeats[i];
        out->ndownbeats = k;
    }
    free(beat);
    free(down);
    return ok;
}
