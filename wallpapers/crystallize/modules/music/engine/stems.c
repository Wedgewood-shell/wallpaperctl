/* Demucs v4 htdemucs (Rouard, Massa, Défossez 2023) source separation,
 * mirroring demucs.api.Separator.separate_tensor (split, overlap 0.25) with
 * the model's STFT, iSTFT and normalization done here and the network core
 * run by OpenVINO. Random time shifts (shifts=1 in the CLI) are not applied. */
#include "stages.h"
#include "ovrt.h"

#include <complex.h>
#include <fftw3.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define L 343980            /* int(7.8 s * 44100): the training segment */
#define NFFT 4096
#define HOP 1024
#define NB 2048             /* frequency bins kept (Nyquist dropped) */
#define T 336               /* ceil(L / HOP) */
#define PAD (HOP / 2 * 3)   /* 1536 */
#define XLEN (L + PAD + PAD + T * HOP - L) /* reflect-padded length: 347116 */
#define OLA_FRAMES (T + 4)
#define OLA_LEN ((OLA_FRAMES - 1) * HOP + NFFT)
#define NSRC 4
#define PI 3.14159265358979323846

static fftwf_plan fwd, inv;
static float window[NFFT], envelope[OLA_LEN];

struct job {
    const char *models;
    const float *wav[2];   /* normalized mix */
    size_t length;
    int nseg;
    atomic_int next;
    float *out[NSRC][2];
    float *wsum;
    pthread_mutex_t lock;
    bool failed;
};

struct worker {
    struct job *job;
    struct net net;
    int req;
    pthread_t thread;
    float *mix, *spec, *x, *xt, *xpad, *frame, *ola;
    fftwf_complex *z;
};

static long reflect(long i, long n)
{
    while (i < 0 || i >= n) {
        if (i < 0) i = -i;
        if (i >= n) i = 2 * (n - 1) - i;
    }
    return i;
}

static void mean_std(const float *x, size_t n, double *mean, double *std)
{
    double s = 0, s2 = 0;
    for (size_t i = 0; i < n; ++i) s += x[i];
    *mean = s / n;
    for (size_t i = 0; i < n; ++i) { double d = x[i] - *mean; s2 += d * d; }
    *std = sqrt(s2 / (n - 1)); /* torch.std is unbiased */
}

/* HTDemucs._spec + _magnitude: complex-as-channels STFT of each channel. */
static void spectrogram(struct worker *w)
{
    for (int c = 0; c < 2; ++c) {
        const float *x = w->mix + (size_t)c * L;
        for (long i = 0; i < XLEN; ++i) w->xpad[i] = x[reflect(i - PAD, L)];
        for (int j = 0; j < T; ++j) {
            long s = (long)j * HOP;
            for (int i = 0; i < NFFT; ++i) w->frame[i] = w->xpad[reflect(s + i, XLEN)] * window[i];
            fftwf_execute_dft_r2c(fwd, w->frame, w->z);
            for (int f = 0; f < NB; ++f) {
                w->spec[((size_t)(c * 2) * NB + f) * T + j] = crealf(w->z[f]) / 64;     /* 1/sqrt(n_fft) */
                w->spec[((size_t)(c * 2 + 1) * NB + f) * T + j] = cimagf(w->z[f]) / 64;
            }
        }
    }
}

/* HTDemucs._ispec of one source channel, returning the L-sample segment. */
static void ispectrogram(struct worker *w, const float *re, const float *im, float *y)
{
    memset(w->ola, 0, sizeof(float) * OLA_LEN);
    for (int j = 0; j < T; ++j) {
        for (int f = 0; f < NB; ++f) w->z[f] = re[(size_t)f * T + j] + I * im[(size_t)f * T + j];
        w->z[NB] = 0;
        fftwf_execute_dft_c2r(inv, w->z, w->frame);
        float *o = w->ola + (size_t)(j + 2) * HOP;
        for (int i = 0; i < NFFT; ++i) o[i] += w->frame[i] * window[i] / 64; /* sqrt(n_fft) / n_fft */
    }
    const int start = NFFT / 2 + PAD;
    for (int i = 0; i < L; ++i) y[i] = w->ola[start + i] / envelope[start + i];
}

static float weight(int i)
{
    const int half = L / 2;
    return (i < half ? i + 1 : L - i) / (float)half;
}

static void *work(void *arg)
{
    struct worker *w = arg;
    struct job *job = w->job;
    const size_t stride = (size_t)(0.75 * L);
    float *y = malloc(sizeof(float) * L), *seg = malloc(sizeof(float) * L);
    for (int k; !job->failed && (k = atomic_fetch_add(&job->next, 1)) < job->nseg;) {
        size_t offset = (size_t)k * stride;
        size_t cl = job->length - offset < (size_t)L ? job->length - offset : L;
        long start = (long)offset - (long)(L - cl) / 2;
        for (int c = 0; c < 2; ++c)
            for (long i = 0; i < L; ++i) {
                long j = start + i;
                w->mix[(size_t)c * L + i] = j >= 0 && j < (long)job->length ? job->wav[c][j] : 0;
            }
        spectrogram(w);
        double mean, std, meant, stdt;
        size_t ns = (size_t)4 * NB * T;
        mean_std(w->spec, ns, &mean, &std);
        mean_std(w->mix, (size_t)2 * L, &meant, &stdt);
        for (size_t i = 0; i < ns; ++i) w->spec[i] = (float)((w->spec[i] - mean) / (1e-5 + std));
        for (size_t i = 0; i < (size_t)2 * L; ++i) w->mix[i] = (float)((w->mix[i] - meant) / (1e-5 + stdt));
        if (!net_run(&w->net, w->req)) { job->failed = true; break; }
        size_t skip = (L - cl) / 2;
        for (int s = 0; s < NSRC; ++s) {
            for (int c = 0; c < 2; ++c) {
                float *xs = w->x + ((size_t)(s * 4 + c * 2) * NB) * T;
                size_t nn = (size_t)2 * NB * T;
                for (size_t i = 0; i < nn; ++i) xs[i] = (float)(xs[i] * std + mean);
                ispectrogram(w, xs, xs + (size_t)NB * T, y);
                const float *xt = w->xt + ((size_t)(s * 2 + c)) * L;
                for (size_t i = 0; i < cl; ++i) seg[i] = (float)(xt[skip + i] * stdt + meant) + y[skip + i];
                pthread_mutex_lock(&job->lock);
                float *o = job->out[s][c] + offset;
                for (size_t i = 0; i < cl; ++i) o[i] += weight((int)i) * seg[i];
                if (s == 0 && c == 0)
                    for (size_t i = 0; i < cl; ++i) job->wsum[offset + i] += weight((int)i);
                pthread_mutex_unlock(&job->lock);
            }
        }
    }
    free(y);
    free(seg);
    return NULL;
}

static bool worker_init(struct worker *w, struct job *job, struct net *net, int req)
{
    memset(w, 0, sizeof(*w));
    w->job = job;
    w->req = req;
    w->net = *net;
    w->mix = fftwf_alloc_real((size_t)2 * L);
    w->spec = fftwf_alloc_real((size_t)4 * NB * T);
    w->x = fftwf_alloc_real((size_t)NSRC * 4 * NB * T);
    w->xt = fftwf_alloc_real((size_t)NSRC * 2 * L);
    w->xpad = fftwf_alloc_real(XLEN);
    w->frame = fftwf_alloc_real(NFFT);
    w->ola = fftwf_alloc_real(OLA_LEN);
    w->z = fftwf_alloc_complex(NFFT / 2 + 1);
    int64_t dmix[3] = {1, 2, L}, dspec[4] = {1, 4, NB, T}, dx[5] = {1, NSRC, 4, NB, T}, dxt[4] = {1, NSRC, 2, L};
    return w->mix && w->spec && w->x && w->xt &&
           net_set_input(&w->net, req, 0, w->mix, 3, dmix) && net_set_input(&w->net, req, 1, w->spec, 4, dspec) &&
           net_set_output(&w->net, req, 0, w->x, 5, dx) && net_set_output(&w->net, req, 1, w->xt, 4, dxt);
}

static void worker_free(struct worker *w)
{
    fftwf_free(w->mix); fftwf_free(w->spec); fftwf_free(w->x); fftwf_free(w->xt);
    fftwf_free(w->xpad); fftwf_free(w->frame); fftwf_free(w->ola); fftwf_free(w->z);
}

bool stems_run(const char *models, const char *device, int cpu_threads, const struct pcm *mix, float *stems[NSTEMS])
{
    size_t n = mix->frames;
    const float *ch[2] = {mix->data[0], mix->channels > 1 ? mix->data[1] : mix->data[0]};
    /* Separator: normalize by the mean and std of the mono reference. */
    double mean = 0, var = 0;
    for (size_t i = 0; i < n; ++i) mean += 0.5 * ((double)ch[0][i] + ch[1][i]);
    mean /= n;
    for (size_t i = 0; i < n; ++i) { double d = 0.5 * ((double)ch[0][i] + ch[1][i]) - mean; var += d * d; }
    double std = sqrt(var / (n - 1)) + 1e-8;

    struct job job = {.models = models, .length = n, .lock = PTHREAD_MUTEX_INITIALIZER};
    float *norm[2];
    for (int c = 0; c < 2; ++c) {
        norm[c] = malloc(sizeof(float) * n);
        for (size_t i = 0; i < n; ++i) norm[c][i] = (float)((ch[c][i] - mean) / std);
        job.wav[c] = norm[c];
    }
    const size_t stride = (size_t)(0.75 * L);
    job.nseg = (int)((n + stride - 1) / stride);
    atomic_init(&job.next, 0);
    for (int s = 0; s < NSRC; ++s)
        for (int c = 0; c < 2; ++c) job.out[s][c] = calloc(n, sizeof(float));
    job.wsum = calloc(n, sizeof(float));

    /* FFT plans and the iSTFT window envelope (sum of squared windows). */
    for (int i = 0; i < NFFT; ++i) window[i] = (float)(0.5 - 0.5 * cos(2 * PI * i / NFFT));
    memset(envelope, 0, sizeof(envelope));
    for (int j = 0; j < OLA_FRAMES; ++j)
        for (int i = 0; i < NFFT; ++i) envelope[(size_t)j * HOP + i] += window[i] * window[i];
    float *a = fftwf_alloc_real(NFFT);
    fftwf_complex *b = fftwf_alloc_complex(NFFT / 2 + 1);
    fwd = fftwf_plan_dft_r2c_1d(NFFT, a, b, FFTW_MEASURE);
    inv = fftwf_plan_dft_c2r_1d(NFFT, b, a, FFTW_MEASURE | FFTW_DESTROY_INPUT);
    fftwf_free(a);
    fftwf_free(b);

    /* Accelerator: two requests so pre/post-processing overlaps inference;
     * the CPU takes segments too unless it is the only device. */
    /* Main device: two requests (accelerator) so one segment's STFT/iSTFT
     * overlaps the next one's inference, or four throughput streams (CPU).
     * With an accelerator, a two-stream CPU helper takes segments too. */
    char xml[1024];
    snprintf(xml, sizeof(xml), "%s/htdemucs.xml", models);
    bool accel = strcmp(device, "CPU") != 0, helper = accel && cpu_threads > 0;
    struct net main_net = {0}, cpu_net = {0};
    struct worker w[8];
    int nw = 0;
    bool ok = accel ? net_load(&main_net, xml, device, "f32", 2, 0, 0)
                    : net_load(&main_net, xml, "CPU", "f32", 4, cpu_threads, 4);
    if (ok && helper) ok = net_load(&cpu_net, xml, "CPU", "f32", 2, cpu_threads, 2);
    for (int r = 0; ok && r < main_net.nreq; ++r) ok = worker_init(&w[nw++], &job, &main_net, r);
    for (int r = 0; ok && helper && r < cpu_net.nreq; ++r) ok = worker_init(&w[nw++], &job, &cpu_net, r);
    if (ok) {
        for (int i = 0; i < nw; ++i) pthread_create(&w[i].thread, NULL, work, &w[i]);
        for (int i = 0; i < nw; ++i) pthread_join(w[i].thread, NULL);
        ok = !job.failed;
    }
    for (int i = 0; i < nw; ++i) worker_free(&w[i]);
    net_free(&main_net);
    if (helper) net_free(&cpu_net);
    fftwf_destroy_plan(fwd);
    fftwf_destroy_plan(inv);

    for (int s = 0; ok && s < NSRC; ++s) {
        /* de-normalize, then demucs' save_audio(clip="rescale"), then mono */
        double peak = 0;
        for (int c = 0; c < 2; ++c)
            for (size_t i = 0; i < n; ++i) {
                float v = (float)(job.out[s][c][i] / job.wsum[i] * std + mean);
                job.out[s][c][i] = v;
                if (fabs(v) > peak) peak = fabs(v);
            }
        double scale = 1 / fmax(1.01 * peak, 1);
        stems[s] = malloc(sizeof(float) * n);
        for (size_t i = 0; i < n; ++i)
            stems[s][i] = (float)(0.5 * (job.out[s][0][i] + job.out[s][1][i]) * scale);
    }
    for (int s = 0; s < NSRC; ++s) for (int c = 0; c < 2; ++c) free(job.out[s][c]);
    free(job.wsum);
    free(norm[0]);
    free(norm[1]);
    return ok;
}
