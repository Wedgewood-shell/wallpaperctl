/* Vocal pitch with CREPE (Kim, Salamon, Li, Bello 2018; torchcrepe weights),
 * mirroring torchcrepe.predict(hop 10 ms, pad=True) with the weighted-argmax
 * decoder. Runs on the separated vocal stem. */
#include "stages.h"
#include "ovrt.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SR 16000
#define WIN 1024
#define HOP 160
#define BINS 360
#define BATCH 512

bool melody_run(const char *models, const char *device, const float *vocals, size_t n, int sr, struct pitch *out)
{
    *out = (struct pitch){0};
    size_t m;
    float *y = resample_mono(vocals, n, sr, SR, &m);
    if (!y) return false;
    int frames = (int)(1 + m / HOP);
    bool gpu = strcmp(device, "CPU") != 0;
    /* full CREPE on the GPU (FP16 matches PyTorch; FP32 there does not);
     * the tiny model on the CPU, where full would take minutes */
    char xml[1024];
    snprintf(xml, sizeof(xml), "%s/crepe_%s.xml", models, gpu ? "full" : "tiny");
    struct net net;
    if (!net_load(&net, xml, device, gpu ? "f16" : "f32", 1, 0, 0)) { free(y); return false; }
    float *in = malloc(sizeof(float) * BATCH * WIN), *prob = malloc(sizeof(float) * BATCH * BINS);
    int64_t din[2] = {BATCH, WIN}, dout[2] = {BATCH, BINS};
    bool ok = net_set_input(&net, 0, 0, in, 2, din) && net_set_output(&net, 0, 0, prob, 2, dout);
    out->hz = malloc(sizeof(float) * frames);
    out->periodicity = malloc(sizeof(float) * frames);
    out->n = frames;
    for (int b0 = 0; ok && b0 < frames; b0 += BATCH) {
        int nb = frames - b0 < BATCH ? frames - b0 : BATCH;
        for (int k = 0; k < BATCH; ++k) {
            float *f = in + (size_t)k * WIN;
            if (k >= nb) { memset(f, 0, sizeof(float) * WIN); continue; }
            /* centered frames over zero padding of WIN/2 */
            long start = (long)(b0 + k) * HOP - WIN / 2;
            double mean = 0, var = 0;
            for (int i = 0; i < WIN; ++i) {
                long j = start + i;
                f[i] = j >= 0 && j < (long)m ? y[j] : 0;
                mean += f[i];
            }
            mean /= WIN;
            for (int i = 0; i < WIN; ++i) { f[i] -= (float)mean; var += (double)f[i] * f[i]; }
            double sd = sqrt(var / (WIN - 1));
            float inv = (float)(1 / (sd > 1e-10 ? sd : 1e-10));
            for (int i = 0; i < WIN; ++i) f[i] *= inv;
        }
        ok = net_run(&net, 0);
        for (int k = 0; ok && k < nb; ++k) {
            const float *p = prob + (size_t)k * BINS;
            int best = 0;
            for (int b = 1; b < BINS; ++b) if (p[b] > p[best]) best = b;
            int lo = best - 4 > 0 ? best - 4 : 0, hi = best + 5 < BINS ? best + 5 : BINS;
            double ws = 0, cs = 0;
            for (int b = lo; b < hi; ++b) { ws += p[b]; cs += p[b] * (20.0 * b + 1997.3794084376191); }
            out->hz[b0 + k] = (float)(10 * pow(2, cs / ws / 1200));
            out->periodicity[b0 + k] = p[best];
        }
    }
    net_free(&net);
    free(in);
    free(prob);
    free(y);
    return ok;
}
