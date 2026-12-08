#ifndef DSP_H
#define DSP_H

/* Signal processing matching the reference Python pipeline (librosa, scipy,
 * torchaudio and Essentia conventions are noted per function). */

#include <stdbool.h>
#include <stddef.h>

/* ---- FFT: cached FFTW single-precision real-to-complex plans ---- */
void fft_init(void);
/* |X|^2 or |X| of a real frame of length n (n/2+1 bins). `in` is clobbered. */
void fft_mag(float *in, int n, float *mag, bool power);

/* ---- windows ---- */
void hann_periodic(float *w, int n);   /* scipy/torch/librosa default */
void hann_symmetric(float *w, int n);  /* Essentia Windowing */

/* ---- framewise spectra ----
 * Centered frames (frame t covers [t*hop - n_fft/2, t*hop + n_fft/2)),
 * padding the signal with zeros (librosa "constant") or reflection
 * (torch "reflect"). Returns frames x (n_fft/2+1) in out (malloc'd). */
enum pad_mode { PAD_ZEROS, PAD_REFLECT };
int stft_mag(const float *x, size_t n, int n_fft, int hop, const float *window, enum pad_mode pad,
             bool power, float **out);
int frame_count(size_t n, int hop); /* 1 + n / hop */

/* ---- mel filter banks: n_mels x (n_fft/2+1), row-major ---- */
float *mel_slaney_librosa(int sr, int n_fft, int n_mels, double fmin, double fmax); /* norm="slaney" */
float *mel_slaney_torch(int sr, int n_fft, int n_mels, double fmin, double fmax);   /* norm=None */
float *mel_essentia_unit_tri(int sr, int n_fft, int n_mels, double fmin, double fmax);
/* out[t][m] = sum_f spec[t][f] * fb[m][f] */
void apply_filterbank(const float *spec, int frames, int bins, const float *fb, int n_mels, float *out);

/* ---- librosa features (hop in samples, center=True, zero padding) ---- */
void rms_db(const float *y, size_t n, int frame_length, int hop, float *out, int frames);
void onset_strength(const float *y, size_t n, int sr, int hop, int n_mels, double fmax, bool median,
                    float *out, int frames);
void spectral_centroid(const float *y, size_t n, int sr, int hop, float *out, int frames);

/* ---- scipy.signal ---- */
struct sos { double b[3], a[3]; };
/* butter(order, [lo, hi] or hi, fs, output="sos"); lo <= 0 means lowpass. Returns sections. */
int butter_sos(int order, double lo, double hi, double fs, struct sos *out);
/* sosfiltfilt with padtype="odd" and the default padlen. In-place on y. */
void sosfiltfilt(const struct sos *s, int nsec, float *y, size_t n);
/* find_peaks(x, height, distance, prominence); returns count, peaks in out (malloc'd). */
int find_peaks(const float *x, int n, double height, int distance, double prominence, int **out);

/* ---- scipy.ndimage (mode="nearest") ---- */
void gaussian_filter1d(const float *x, int n, double sigma, float *out); /* truncate=4.0 */
/* ITU-R BS.1770-4 integrated loudness of nch planar channels, in LUFS. */
double integrated_lufs(const float *const *ch, int nch, size_t n, int sr);
void median_filter1d(const double *x, int n, int size, double *out);
void uniform_filter1d(const double *x, int n, int size, double *out);

/* ---- numpy ---- */
double percentile(const float *x, int n, double q); /* linear interpolation */
double median_d(const double *x, int n);
void norm01(const float *x, int n, double lo_pct, double hi_pct, float *out);

#endif
