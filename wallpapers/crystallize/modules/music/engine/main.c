/* crystal-analyze: offline music analysis for niri-wallpaper-renderer.
 *
 * Decodes a song, runs Beat This!, Demucs and the Essentia mood models with
 * OpenVINO (Intel GPU / CPU), derives kicks, energy, tension, sections, drops
 * and an absolute intensity, and writes the renderer's music track. */
#include "analysis.h"
#include "audio_io.h"
#include "dsp.h"
#include "ovrt.h"
#include "stages.h"

#include <getopt.h>
#include <libgen.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
}

static void usage(FILE *f, const char *argv0)
{
    fprintf(f,
            "Usage: %s [options] AUDIO MUSIC.txt\n"
            "  -d, --device DEV    accelerator for the networks: GPU (default if present), CPU\n"
            "  -m, --models DIR    OpenVINO models (default: models/ beside build/)\n"
            "  -j, --threads N     CPU inference threads: with an accelerator, a CPU worker that also\n"
            "                      takes Demucs segments (default 6, 0 = none); on CPU alone, all (0 = all)\n"
            "      --json FILE     also write beats, kicks, sections and mood as JSON\n"
            "  -q, --quiet         no progress output\n",
            argv0);
}

struct beat_task { const char *models, *device; const float *mono; size_t n; struct beats out; bool ok; double secs; };
struct mood_task { const char *models; const float *mono; size_t n; struct mood out; bool ok; double secs; };

static void *beat_thread(void *arg)
{
    struct beat_task *t = arg;
    double t0 = now();
    t->ok = beats_run(t->models, t->device, t->mono, t->n, 44100, &t->out);
    t->secs = now() - t0;
    return NULL;
}

static void *mood_thread(void *arg)
{
    struct mood_task *t = arg;
    double t0 = now();
    t->ok = mood_run(t->models, "CPU", t->mono, t->n, 44100, &t->out);
    t->secs = now() - t0;
    return NULL;
}

int main(int argc, char **argv)
{
    char default_models[4096];
    {
        /* <exe>/../models, i.e. the project's models/ next to build/ */
        char exe[4096];
        ssize_t k = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
        exe[k > 0 ? k : 0] = 0;
        snprintf(default_models, sizeof(default_models), "%s/../models", dirname(exe));
    }
    const char *models = default_models, *device = NULL, *json_path = NULL, *dump = NULL;
    int threads = -1;
    bool quiet = false;
    static const struct option opts[] = {
        {"device", required_argument, 0, 'd'}, {"models", required_argument, 0, 'm'},
        {"threads", required_argument, 0, 'j'}, {"json", required_argument, 0, 'J'},
        {"quiet", no_argument, 0, 'q'}, {"help", no_argument, 0, 'h'},
        {"dump-stems", required_argument, 0, 'S'}, {0}};
    for (int c; (c = getopt_long(argc, argv, "d:m:j:qh", opts, NULL)) != -1;) {
        switch (c) {
        case 'd': device = optarg; break;
        case 'm': models = optarg; break;
        case 'j': threads = atoi(optarg); break;
        case 'J': json_path = optarg; break;
        case 'S': dump = optarg; break;
        case 'q': quiet = true; break;
        case 'h': usage(stdout, argv[0]); return 0;
        default: usage(stderr, argv[0]); return 2;
        }
    }
    if (argc - optind != 2) { usage(stderr, argv[0]); return 2; }
    const char *audio = argv[optind], *out_path = argv[optind + 1];

    char cache[4200];
    snprintf(cache, sizeof(cache), "%s/cache", models);
    if (!ovrt_init(cache)) return 1;
    if (!device) device = ovrt_has("GPU") ? "GPU" : "CPU";
    if (threads < 0) threads = strcmp(device, "CPU") ? 6 : 0;
    if (!ovrt_has(device)) { fprintf(stderr, "device %s not available (have: %s)\n", device, ovrt_devices()); return 1; }
    fft_init();

    double t0 = now();
    struct pcm pcm;
    if (!pcm_load(audio, 44100, &pcm)) return 1;
    size_t n = pcm.frames;
    float *mono = malloc(sizeof(float) * n);
    for (size_t i = 0; i < n; ++i)
        mono[i] = pcm.channels > 1 ? 0.5f * (pcm.data[0][i] + pcm.data[1][i]) : pcm.data[0][i];
    const float *chans[2] = {pcm.data[0], pcm.data[pcm.channels > 1 ? 1 : 0]};
    double lufs = integrated_lufs(chans, pcm.channels > 1 ? 2 : 1, n, 44100);
    double t_decode = now() - t0;
    if (!quiet) {
        fprintf(stderr, "decoded %.1f s of audio in %.2f s; networks on %s", n / 44100.0, t_decode, device);
        if (strcmp(device, "CPU") && threads) fprintf(stderr, " + %d CPU threads", threads);
        fprintf(stderr, "\n");
    }

    /* Beats and mood run alongside Demucs, which dominates. */
    struct beat_task bt = {.models = models, .device = device, .mono = mono, .n = n};
    struct mood_task mt = {.models = models, .mono = mono, .n = n};
    pthread_t tb, tm;
    pthread_create(&tb, NULL, beat_thread, &bt);
    pthread_create(&tm, NULL, mood_thread, &mt);
    double ts = now();
    float *stems[NSTEMS] = {0};
    bool ok = stems_run(models, device, threads, &pcm, stems);
    double t_stems = now() - ts;
    pthread_join(tb, NULL);
    pthread_join(tm, NULL);
    if (dump) {
        char path[4200];
        snprintf(path, sizeof(path), "%s/mix.f32", dump); /* interleaved stereo */
        FILE *f = fopen(path, "wb");
        for (size_t i = 0; f && i < n; ++i) {
            float v[2] = {pcm.data[0][i], pcm.data[pcm.channels > 1][i]};
            fwrite(v, sizeof(float), 2, f);
        }
        if (f) fclose(f);
    }
    pcm_free(&pcm);
    ok = ok && bt.ok && mt.ok;
    if (!quiet) fprintf(stderr, "stems %.2f s, beats %.2f s, mood %.2f s (concurrent)\n", t_stems, bt.secs, mt.secs);

    if (ok && dump) {
        /* raw float32 mono stems, for checking against the Python pipeline */
        static const char *names[NSTEMS] = {"drums", "bass", "other", "vocals"};
        for (int s = 0; s < NSTEMS; ++s) {
            char path[4200];
            snprintf(path, sizeof(path), "%s/%s.f32", dump, names[s]);
            FILE *f = fopen(path, "wb");
            if (!f || fwrite(stems[s], sizeof(float), n, f) != n) perror(path);
            if (f) fclose(f);
        }
    }
    struct pitch pitch = {0};
    if (ok) {
        double tp = now();
        ok = melody_run(models, device, stems[STEM_VOCALS], n, 44100, &pitch);
        if (!quiet) fprintf(stderr, "vocal pitch %.2f s\n", now() - tp);
        if (ok && dump) {
            char path[4200];
            snprintf(path, sizeof(path), "%s/pitch.f32", dump); /* hz, periodicity per 10 ms */
            FILE *f = fopen(path, "wb");
            for (int i = 0; f && i < pitch.n; ++i) {
                float v[2] = {pitch.hz[i], pitch.periodicity[i]};
                fwrite(v, sizeof(float), 2, f);
            }
            if (f) fclose(f);
        }
    }
    if (ok) {
        double tf = now();
        FILE *music = fopen(out_path, "w"), *json = json_path ? fopen(json_path, "w") : NULL;
        if (!music || (json_path && !json)) { perror("output"); return 1; }
        struct inputs in = {.mix = mono, .n = n, .beats = &bt.out, .mood = &mt.out, .pitch = &pitch, .lufs = lufs};
        memcpy(in.stems, stems, sizeof(stems));
        ok = analysis_write(&in, music, json, !quiet);
        ok = (fclose(music) == 0) && ok;
        if (json) ok = (fclose(json) == 0) && ok;
        if (!quiet) fprintf(stderr, "features and structure %.2f s; total %.2f s\n", now() - tf, now() - t0);
    }
    for (int s = 0; s < NSTEMS; ++s) free(stems[s]);
    free(pitch.hz);
    free(pitch.periodicity);
    free(mono);
    ovrt_close();
    if (!ok) fprintf(stderr, "analysis failed\n");
    return ok ? 0 : 1;
}
