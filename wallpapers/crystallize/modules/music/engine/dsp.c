#include "dsp.h"

#include <complex.h>
#include <fftw3.h>
#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#define PI 3.14159265358979323846

/* ------------------------------------------------------------------ FFT */

struct plan { int n; fftwf_plan p; float *in; fftwf_complex *out; };
static struct plan plans[16];
static int nplans;
static pthread_mutex_t plan_lock = PTHREAD_MUTEX_INITIALIZER;
static _Thread_local struct { int n; float *in; fftwf_complex *out; } scratch[8];

void fft_init(void) { fftwf_make_planner_thread_safe(); }

static fftwf_plan get_plan(int n)
{
    pthread_mutex_lock(&plan_lock);
    for (int i = 0; i < nplans; ++i)
        if (plans[i].n == n) { pthread_mutex_unlock(&plan_lock); return plans[i].p; }
    struct plan *p = &plans[nplans++];
    p->n = n;
    p->in = fftwf_alloc_real(n);
    p->out = fftwf_alloc_complex(n / 2 + 1);
    p->p = fftwf_plan_dft_r2c_1d(n, p->in, p->out, FFTW_MEASURE | FFTW_DESTROY_INPUT);
    pthread_mutex_unlock(&plan_lock);
    return p->p;
}

void fft_mag(float *in, int n, float *mag, bool power)
{
    fftwf_plan p = get_plan(n);
    int slot = 0;
    while (slot < 8 && scratch[slot].n && scratch[slot].n != n) ++slot;
    if (slot == 8) abort();
    if (!scratch[slot].n) {
        scratch[slot].n = n;
        scratch[slot].in = fftwf_alloc_real(n);
        scratch[slot].out = fftwf_alloc_complex(n / 2 + 1);
    }
    memcpy(scratch[slot].in, in, sizeof(float) * n);
    fftwf_execute_dft_r2c(p, scratch[slot].in, scratch[slot].out);
    for (int k = 0; k <= n / 2; ++k) {
        float re = crealf(scratch[slot].out[k]), im = cimagf(scratch[slot].out[k]);
        float m2 = re * re + im * im;
        mag[k] = power ? m2 : sqrtf(m2);
    }
}

/* -------------------------------------------------------------- windows */

void hann_periodic(float *w, int n)
{
    for (int i = 0; i < n; ++i) w[i] = (float)(0.5 - 0.5 * cos(2 * PI * i / n));
}

void hann_symmetric(float *w, int n)
{
    for (int i = 0; i < n; ++i) w[i] = (float)(0.5 - 0.5 * cos(2 * PI * i / (n - 1)));
}

/* --------------------------------------------------------------- frames */

int frame_count(size_t n, int hop) { return (int)(1 + n / (size_t)hop); }

static float sample(const float *x, long n, long i, enum pad_mode pad)
{
    if (i >= 0 && i < n) return x[i];
    if (pad == PAD_ZEROS) return 0;
    /* numpy/torch "reflect": edge sample not repeated */
    while (i < 0 || i >= n) {
        if (i < 0) i = -i;
        if (i >= n) i = 2 * (n - 1) - i;
    }
    return x[i];
}

int stft_mag(const float *x, size_t n, int n_fft, int hop, const float *window, enum pad_mode pad,
             bool power, float **out)
{
    int frames = frame_count(n, hop), bins = n_fft / 2 + 1;
    float *s = malloc(sizeof(float) * (size_t)frames * bins);
    if (!s) return -1;
    #pragma omp parallel
    {
        float *buf = malloc(sizeof(float) * n_fft);
        #pragma omp for schedule(static)
        for (int t = 0; t < frames; ++t) {
            long start = (long)t * hop - n_fft / 2;
            if (start >= 0 && start + n_fft <= (long)n)
                for (int i = 0; i < n_fft; ++i) buf[i] = x[start + i] * window[i];
            else
                for (int i = 0; i < n_fft; ++i) buf[i] = sample(x, (long)n, start + i, pad) * window[i];
            fft_mag(buf, n_fft, s + (size_t)t * bins, power);
        }
        free(buf);
    }
    *out = s;
    return frames;
}

/* ---------------------------------------------------------------- mel */

static double hz_to_mel_slaney(double f)
{
    const double f_sp = 200.0 / 3, min_log_hz = 1000, min_log_mel = min_log_hz / f_sp, logstep = log(6.4) / 27;
    return f >= min_log_hz ? min_log_mel + log(f / min_log_hz) / logstep : f / f_sp;
}

static double mel_to_hz_slaney(double m)
{
    const double f_sp = 200.0 / 3, min_log_hz = 1000, min_log_mel = min_log_hz / f_sp, logstep = log(6.4) / 27;
    return m >= min_log_mel ? min_log_hz * exp(logstep * (m - min_log_mel)) : f_sp * m;
}

static float *triangles(int sr, int n_fft, int n_mels, double fmin, double fmax, bool slaney_norm)
{
    int bins = n_fft / 2 + 1;
    float *fb = calloc((size_t)n_mels * bins, sizeof(float));
    double *mel_f = malloc(sizeof(double) * (n_mels + 2));
    if (!fb || !mel_f) { free(fb); free(mel_f); return NULL; }
    double lo = hz_to_mel_slaney(fmin), hi = hz_to_mel_slaney(fmax);
    for (int i = 0; i < n_mels + 2; ++i) mel_f[i] = mel_to_hz_slaney(lo + (hi - lo) * i / (n_mels + 1));
    for (int m = 0; m < n_mels; ++m) {
        double d0 = mel_f[m + 1] - mel_f[m], d1 = mel_f[m + 2] - mel_f[m + 1];
        double enorm = slaney_norm ? 2.0 / (mel_f[m + 2] - mel_f[m]) : 1;
        for (int k = 0; k < bins; ++k) {
            double f = (double)sr / 2 * k / (bins - 1);
            double lower = (f - mel_f[m]) / d0, upper = (mel_f[m + 2] - f) / d1;
            double w = lower < upper ? lower : upper;
            fb[(size_t)m * bins + k] = (float)((w > 0 ? w : 0) * enorm);
        }
    }
    free(mel_f);
    return fb;
}

float *mel_slaney_librosa(int sr, int n_fft, int n_mels, double fmin, double fmax)
{
    return triangles(sr, n_fft, n_mels, fmin, fmax, true);
}

float *mel_slaney_torch(int sr, int n_fft, int n_mels, double fmin, double fmax)
{
    return triangles(sr, n_fft, n_mels, fmin, fmax, false);
}

/* Essentia MelBands(warpingFormula=slaneyMel, weighting=linear,
 * normalize=unit_tri): triangles over bins ceil(f_i/df)..floor(f_{i+2}/df),
 * divided by the theoretical triangle area (in Hz). */
float *mel_essentia_unit_tri(int sr, int n_fft, int n_mels, double fmin, double fmax)
{
    int bins = n_fft / 2 + 1;
    float *fb = calloc((size_t)n_mels * bins, sizeof(float));
    float *edges = malloc(sizeof(float) * (n_mels + 2));
    if (!fb || !edges) { free(fb); free(edges); return NULL; }
    /* Essentia uses single precision (Real = float) throughout. */
    float lo = (float)hz_to_mel_slaney(fmin), hi = (float)hz_to_mel_slaney(fmax);
    float inc = (hi - lo) / (n_mels + 1), mel = lo;
    for (int i = 0; i < n_mels + 2; ++i) { edges[i] = (float)mel_to_hz_slaney(mel); mel += inc; }
    float scale = ((float)sr / 2.0f) / (bins - 1);
    for (int i = 0; i < n_mels; ++i) {
        float s1 = edges[i + 1] - edges[i], s2 = edges[i + 2] - edges[i + 1];
        int j0 = (int)ceilf(edges[i] / scale), j1 = (int)floorf(edges[i + 2] / scale);
        float area = (s1 + s2) / 2;
        for (int j = j0; j <= j1 && j < bins; ++j) {
            float f = j * scale, w = f < edges[i + 1] ? (f - edges[i]) / s1 : (edges[i + 2] - f) / s2;
            fb[(size_t)i * bins + j] = w / area;
        }
    }
    free(edges);
    return fb;
}

void apply_filterbank(const float *spec, int frames, int bins, const float *fb, int n_mels, float *out)
{
    /* Each band only touches a contiguous run of bins. */
    int *lo = malloc(sizeof(int) * n_mels), *hi = malloc(sizeof(int) * n_mels);
    for (int m = 0; m < n_mels; ++m) {
        lo[m] = bins; hi[m] = -1;
        for (int k = 0; k < bins; ++k)
            if (fb[(size_t)m * bins + k] != 0) { if (k < lo[m]) lo[m] = k; hi[m] = k; }
    }
    #pragma omp parallel for schedule(static)
    for (int t = 0; t < frames; ++t) {
        const float *s = spec + (size_t)t * bins;
        for (int m = 0; m < n_mels; ++m) {
            const float *w = fb + (size_t)m * bins;
            double acc = 0;
            for (int k = lo[m]; k <= hi[m]; ++k) acc += (double)s[k] * w[k];
            out[(size_t)t * n_mels + m] = (float)acc;
        }
    }
    free(lo);
    free(hi);
}

/* ------------------------------------------------------------- features */

void rms_db(const float *y, size_t n, int frame_length, int hop, float *out, int frames)
{
    /* librosa.feature.rms(center=True, pad_mode="constant") then
     * amplitude_to_db(ref=1, amin=1e-5, top_db=None). Running sums in double. */
    int half = frame_length / 2;
    #pragma omp parallel for schedule(static)
    for (int t = 0; t < frames; ++t) {
        long start = (long)t * hop - half;
        double acc = 0;
        for (long i = start; i < start + frame_length; ++i)
            if (i >= 0 && i < (long)n) acc += (double)y[i] * y[i];
        double p = acc / frame_length;
        out[t] = (float)(10 * log10(p > 1e-10 ? p : 1e-10));
    }
}

void onset_strength(const float *y, size_t n, int sr, int hop, int n_mels, double fmax, bool median,
                    float *out, int frames)
{
    /* librosa.onset.onset_strength: power mel (n_fft 2048, slaney), power_to_db
     * (top_db 80 below the global max), positive first difference, mean or
     * median over bands, shifted right by 1 + n_fft / (2 hop). */
    const int n_fft = 2048, bins = n_fft / 2 + 1;
    float window[2048], *spec = NULL;
    hann_periodic(window, n_fft);
    int nf = stft_mag(y, n, n_fft, hop, window, PAD_ZEROS, true, &spec);
    float *fb = mel_slaney_librosa(sr, n_fft, n_mels, 0, fmax);
    float *mel = malloc(sizeof(float) * (size_t)nf * n_mels);
    apply_filterbank(spec, nf, bins, fb, n_mels, mel);
    free(spec);
    free(fb);
    float peak = -INFINITY;
    for (size_t i = 0; i < (size_t)nf * n_mels; ++i) {
        mel[i] = 10 * log10f(mel[i] > 1e-10f ? mel[i] : 1e-10f);
        if (mel[i] > peak) peak = mel[i];
    }
    for (size_t i = 0; i < (size_t)nf * n_mels; ++i) if (mel[i] < peak - 80) mel[i] = peak - 80;
    int shift = 1 + n_fft / (2 * hop);
    float *diff = malloc(sizeof(float) * n_mels);
    for (int t = 0; t < frames; ++t) {
        int src = t - shift + 1; /* onset_env[t] = S[src] - S[src - 1] */
        if (src < 1 || src >= nf) { out[t] = 0; continue; }
        const float *a = mel + (size_t)src * n_mels, *b = a - n_mels;
        double acc = 0;
        for (int m = 0; m < n_mels; ++m) {
            float d = a[m] - b[m];
            diff[m] = d > 0 ? d : 0;
            acc += diff[m];
        }
        if (!median) { out[t] = (float)(acc / n_mels); continue; }
        /* numpy median: mean of the middle two for even counts */
        for (int i = 1; i < n_mels; ++i) {
            float v = diff[i];
            int j = i - 1;
            while (j >= 0 && diff[j] > v) { diff[j + 1] = diff[j]; --j; }
            diff[j + 1] = v;
        }
        out[t] = n_mels % 2 ? diff[n_mels / 2] : 0.5f * (diff[n_mels / 2 - 1] + diff[n_mels / 2]);
    }
    free(diff);
    free(mel);
}

void spectral_centroid(const float *y, size_t n, int sr, int hop, float *out, int frames)
{
    const int n_fft = 2048, bins = n_fft / 2 + 1;
    float window[2048], *spec = NULL;
    hann_periodic(window, n_fft);
    int nf = stft_mag(y, n, n_fft, hop, window, PAD_ZEROS, false, &spec);
    for (int t = 0; t < frames; ++t) {
        if (t >= nf) { out[t] = out[nf - 1]; continue; }
        const float *s = spec + (size_t)t * bins;
        double sum = 0, wsum = 0;
        for (int k = 0; k < bins; ++k) { sum += s[k]; wsum += s[k] * ((double)sr * k / n_fft); }
        out[t] = sum > 1e-30 ? (float)(wsum / sum) : 0;
    }
    free(spec);
}

/* -------------------------------------------------------- Butterworth */

int butter_sos(int order, double lo, double hi, double fs, struct sos *out)
{
    /* scipy.signal.butter: analog prototype, prewarped frequency transform,
     * bilinear transform; zeros/poles grouped into biquads with the gain on
     * the first section. */
    double complex poles[16], zeros[16];
    int np = 0, nz = 0;
    double fs2 = 2 * fs;
    double whi = fs2 * tan(PI * hi / fs), wlo = lo > 0 ? fs2 * tan(PI * lo / fs) : 0;
    double complex k = 1;
    double complex proto[8];
    for (int i = 0; i < order; ++i) {
        int m = -order + 1 + 2 * i;
        proto[i] = -cexp(I * PI * m / (2.0 * order));
    }
    if (lo <= 0) { /* lp2lp */
        for (int i = 0; i < order; ++i) poles[np++] = whi * proto[i];
        k = cpow(whi, order);
    } else { /* lp2bp */
        double bw = whi - wlo, w0 = sqrt(wlo * whi);
        for (int i = 0; i < order; ++i) {
            double complex p = proto[i] * bw / 2;
            double complex r = csqrt(p * p - w0 * w0);
            poles[np++] = p + r;
            poles[np++] = p - r;
        }
        for (int i = 0; i < order; ++i) zeros[nz++] = 0;
        k = cpow(bw, order);
    }
    /* bilinear_zpk */
    double complex num = 1, den = 1;
    for (int i = 0; i < nz; ++i) num *= fs2 - zeros[i];
    for (int i = 0; i < np; ++i) den *= fs2 - poles[i];
    double complex zd[16], pd[16];
    for (int i = 0; i < nz; ++i) zd[i] = (fs2 + zeros[i]) / (fs2 - zeros[i]);
    for (int i = 0; i < np; ++i) pd[i] = (fs2 + poles[i]) / (fs2 - poles[i]);
    for (int i = nz; i < np; ++i) zd[i] = -1; /* zeros at Nyquist for the missing degree */
    k *= num / den;
    /* pair complex-conjugate poles; zeros in the same order (real, so any pairing) */
    int nsec = np / 2, used[16] = {0}, sec = 0;
    for (int i = 0; i < np; ++i) {
        if (used[i]) continue;
        int j = -1;
        for (int c = i + 1; c < np; ++c)
            if (!used[c] && cabs(pd[c] - conj(pd[i])) < 1e-9 * (1 + cabs(pd[i]))) { j = c; break; }
        if (j < 0) for (int c = i + 1; c < np; ++c) if (!used[c]) { j = c; break; }
        used[i] = used[j] = 1;
        double complex z1 = zd[2 * sec], z2 = zd[2 * sec + 1];
        double complex p1 = pd[i], p2 = pd[j];
        struct sos *s = &out[sec];
        s->b[0] = 1; s->b[1] = creal(-(z1 + z2)); s->b[2] = creal(z1 * z2);
        s->a[0] = 1; s->a[1] = creal(-(p1 + p2)); s->a[2] = creal(p1 * p2);
        ++sec;
    }
    double g = creal(k);
    for (int i = 0; i < 3; ++i) out[0].b[i] *= g;
    return nsec;
}

static void sosfilt_zi(const struct sos *s, int nsec, double (*zi)[2])
{
    double scale = 1;
    for (int i = 0; i < nsec; ++i) {
        const double *b = s[i].b, *a = s[i].a;
        double B0 = b[1] - a[1] * b[0], B1 = b[2] - a[2] * b[0];
        double z0 = (B0 + B1) / (1 + a[1] + a[2]);
        zi[i][0] = scale * z0;
        zi[i][1] = scale * (B1 - a[2] * z0);
        scale *= (b[0] + b[1] + b[2]) / (a[0] + a[1] + a[2]);
    }
}

static void sosfilt(const struct sos *s, int nsec, double *x, size_t n, double (*z)[2])
{
    for (int k = 0; k < nsec; ++k) {
        double b0 = s[k].b[0], b1 = s[k].b[1], b2 = s[k].b[2], a1 = s[k].a[1], a2 = s[k].a[2];
        double z0 = z[k][0], z1 = z[k][1];
        for (size_t i = 0; i < n; ++i) {
            double xi = x[i], yi = b0 * xi + z0;
            z0 = b1 * xi - a1 * yi + z1;
            z1 = b2 * xi - a2 * yi;
            x[i] = yi;
        }
    }
}

void sosfiltfilt(const struct sos *s, int nsec, float *y, size_t n)
{
    size_t pad = 3 * (2 * (size_t)nsec + 1);
    if (n <= pad) return;
    size_t m = n + 2 * pad;
    double *e = malloc(sizeof(double) * m);
    for (size_t i = 0; i < pad; ++i) e[i] = 2.0 * y[0] - y[pad - i];
    for (size_t i = 0; i < n; ++i) e[pad + i] = y[i];
    for (size_t i = 0; i < pad; ++i) e[pad + n + i] = 2.0 * y[n - 1] - y[n - 2 - i];
    double zi[8][2], z[8][2];
    sosfilt_zi(s, nsec, zi);
    for (int k = 0; k < nsec; ++k) { z[k][0] = zi[k][0] * e[0]; z[k][1] = zi[k][1] * e[0]; }
    sosfilt(s, nsec, e, m, z);
    for (size_t i = 0; i < m / 2; ++i) { double t = e[i]; e[i] = e[m - 1 - i]; e[m - 1 - i] = t; }
    for (int k = 0; k < nsec; ++k) { z[k][0] = zi[k][0] * e[0]; z[k][1] = zi[k][1] * e[0]; }
    sosfilt(s, nsec, e, m, z);
    for (size_t i = 0; i < n; ++i) y[i] = (float)e[m - 1 - pad - i];
    free(e);
}

/* ---------------------------------------------------------- find_peaks */

int find_peaks(const float *x, int n, double height, int distance, double prominence, int **out)
{
    int *peaks = malloc(sizeof(int) * (n / 2 + 1)), np = 0;
    /* _local_maxima_1d: plateaus count at their middle */
    for (int i = 1; i < n - 1;) {
        if (x[i - 1] < x[i]) {
            int ahead = i + 1;
            while (ahead < n - 1 && x[ahead] == x[i]) ++ahead;
            if (x[ahead] < x[i]) {
                peaks[np++] = (i + ahead - 1) / 2;
                i = ahead;
                continue;
            }
        }
        ++i;
    }
    int k = 0;
    for (int i = 0; i < np; ++i) if (x[peaks[i]] >= height) peaks[k++] = peaks[i];
    np = k;
    if (distance > 1 && np > 1) {
        /* _select_by_peak_distance: highest first, drop neighbours closer than distance */
        int *order = malloc(sizeof(int) * np);
        char *keep = malloc(np);
        for (int i = 0; i < np; ++i) { order[i] = i; keep[i] = 1; }
        /* stable argsort by height (ascending), visited from the back */
        for (int i = 1; i < np; ++i) {
            int v = order[i], j = i - 1;
            while (j >= 0 && x[peaks[order[j]]] > x[peaks[v]]) { order[j + 1] = order[j]; --j; }
            order[j + 1] = v;
        }
        for (int i = np - 1; i >= 0; --i) {
            int j = order[i];
            if (!keep[j]) continue;
            for (int l = j - 1; l >= 0 && peaks[j] - peaks[l] < distance; --l) keep[l] = 0;
            for (int l = j + 1; l < np && peaks[l] - peaks[j] < distance; ++l) keep[l] = 0;
        }
        k = 0;
        for (int i = 0; i < np; ++i) if (keep[i]) peaks[k++] = peaks[i];
        np = k;
        free(order);
        free(keep);
    }
    if (prominence > -INFINITY) {
        k = 0;
        for (int i = 0; i < np; ++i) {
            int p = peaks[i];
            float lmin = x[p], rmin = x[p];
            for (int j = p - 1; j >= 0 && x[j] <= x[p]; --j) if (x[j] < lmin) lmin = x[j];
            for (int j = p + 1; j < n && x[j] <= x[p]; ++j) if (x[j] < rmin) rmin = x[j];
            double prom = x[p] - (lmin > rmin ? lmin : rmin);
            if (prom >= prominence) peaks[k++] = p;
        }
        np = k;
    }
    *out = peaks;
    return np;
}

/* ------------------------------------------------------------- ndimage */

void gaussian_filter1d(const float *x, int n, double sigma, float *out)
{
    int r = (int)(4.0 * sigma + 0.5);
    double *w = malloc(sizeof(double) * (2 * r + 1)), sum = 0;
    for (int i = -r; i <= r; ++i) sum += w[i + r] = exp(-0.5 * i * i / (sigma * sigma));
    for (int i = 0; i <= 2 * r; ++i) w[i] /= sum;
    #pragma omp parallel for schedule(static)
    for (int i = 0; i < n; ++i) {
        double acc = 0;
        for (int k = -r; k <= r; ++k) {
            int j = i + k;
            j = j < 0 ? 0 : j >= n ? n - 1 : j;
            acc += w[k + r] * x[j];
        }
        out[i] = (float)acc;
    }
    free(w);
}

static int cmp_d(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

void median_filter1d(const double *x, int n, int size, double *out)
{
    double *win = malloc(sizeof(double) * size);
    int origin = size / 2;
    for (int i = 0; i < n; ++i) {
        for (int k = 0; k < size; ++k) {
            int j = i + k - origin;
            j = j < 0 ? 0 : j >= n ? n - 1 : j;
            win[k] = x[j];
        }
        qsort(win, size, sizeof(double), cmp_d);
        out[i] = win[size / 2];
    }
    free(win);
}

void uniform_filter1d(const double *x, int n, int size, double *out)
{
    int origin = size / 2;
    for (int i = 0; i < n; ++i) {
        double acc = 0;
        for (int k = 0; k < size; ++k) {
            int j = i + k - origin;
            j = j < 0 ? 0 : j >= n ? n - 1 : j;
            acc += x[j];
        }
        out[i] = acc / size;
    }
}

/* -------------------------------------------------------------- numpy */

static int cmp_f(const void *a, const void *b)
{
    float x = *(const float *)a, y = *(const float *)b;
    return (x > y) - (x < y);
}

double percentile(const float *x, int n, double q)
{
    if (n <= 0) return 0;
    float *s = malloc(sizeof(float) * n);
    memcpy(s, x, sizeof(float) * n);
    qsort(s, n, sizeof(float), cmp_f);
    double pos = q / 100 * (n - 1);
    int i = (int)floor(pos);
    double f = pos - i, v = i + 1 < n ? s[i] + (s[i + 1] - (double)s[i]) * f : s[i];
    free(s);
    return v;
}

double median_d(const double *x, int n)
{
    double *s = malloc(sizeof(double) * n);
    memcpy(s, x, sizeof(double) * n);
    qsort(s, n, sizeof(double), cmp_d);
    double m = n % 2 ? s[n / 2] : 0.5 * (s[n / 2 - 1] + s[n / 2]);
    free(s);
    return m;
}

void norm01(const float *x, int n, double lo_pct, double hi_pct, float *out)
{
    double lo = percentile(x, n, lo_pct), hi = percentile(x, n, hi_pct);
    double d = hi - lo > 1e-9 ? hi - lo : 1e-9;
    for (int i = 0; i < n; ++i) {
        double v = (x[i] - lo) / d;
        out[i] = (float)(v < 0 ? 0 : v > 1 ? 1 : v);
    }
}

/* ITU-R BS.1770-4 integrated loudness (LUFS): K-weighting (a high shelf and
 * a high-pass, designed for the sample rate as in pyloudnorm), 400 ms blocks
 * every 100 ms, absolute gate at -70 LUFS and relative gate at -10 LU. */
double integrated_lufs(const float *const *ch, int nch, size_t n, int sr)
{
    double b[2][3], a[2][3];
    {
        double f0 = 1681.974450955533, G = 3.999843853973347, Q = 0.7071752369554196;
        double K = tan(M_PI * f0 / sr), Vh = pow(10, G / 20), Vb = pow(Vh, 0.4996667741545416);
        double a0 = 1 + K / Q + K * K;
        b[0][0] = (Vh + Vb * K / Q + K * K) / a0; b[0][1] = 2 * (K * K - Vh) / a0; b[0][2] = (Vh - Vb * K / Q + K * K) / a0;
        a[0][1] = 2 * (K * K - 1) / a0; a[0][2] = (1 - K / Q + K * K) / a0;
    }
    {
        double f0 = 38.13547087602444, Q = 0.5003270373238773, K = tan(M_PI * f0 / sr);
        double a0 = 1 + K / Q + K * K;
        b[1][0] = 1; b[1][1] = -2; b[1][2] = 1;
        a[1][1] = 2 * (K * K - 1) / a0; a[1][2] = (1 - K / Q + K * K) / a0;
    }
    size_t step = (size_t)sr / 10, win = 4 * step;
    if (n < win) return -70;
    size_t nblk = (n - win) / step + 1, nseg = n / step;
    double *seg = calloc(nseg, sizeof(double)); /* summed channel power per 100 ms */
    for (int c = 0; c < nch; ++c) {
        double s1[2] = {0}, s2[2] = {0};
        for (size_t i = 0; i < nseg * step; ++i) {
            double x = ch[c][i];
            for (int k = 0; k < 2; ++k) { /* transposed direct form II */
                double y = b[k][0] * x + s1[k];
                s1[k] = b[k][1] * x - a[k][1] * y + s2[k];
                s2[k] = b[k][2] * x - a[k][2] * y;
                x = y;
            }
            seg[i / step] += x * x;
        }
    }
    double *z = malloc(sizeof(double) * nblk);
    for (size_t k = 0; k < nblk; ++k) z[k] = (seg[k] + seg[k + 1] + seg[k + 2] + seg[k + 3]) / win;
    free(seg);
    double sum = 0;
    size_t cnt = 0;
    for (size_t k = 0; k < nblk; ++k) if (-0.691 + 10 * log10(z[k] + 1e-20) > -70) { sum += z[k]; ++cnt; }
    if (!cnt) { free(z); return -70; }
    double rel = -0.691 + 10 * log10(sum / cnt) - 10;
    sum = 0; cnt = 0;
    for (size_t k = 0; k < nblk; ++k) {
        double l = -0.691 + 10 * log10(z[k] + 1e-20);
        if (l > -70 && l > rel) { sum += z[k]; ++cnt; }
    }
    free(z);
    return cnt ? -0.691 + 10 * log10(sum / cnt) : -70;
}
