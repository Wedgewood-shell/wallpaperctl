/* Fixed workload: CPU cost of one simulation step plus one scene render,
 * independent of GL uploads, presentation and the compositor. */
#include "scene.h"

#include <stdio.h>
#include <time.h>

static struct sim sim;

static double cpu_time(void)
{
    struct timespec t;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
}

int main(void)
{
    struct settings cfg;
    settings_default(&cfg);
    struct frame wide = {0}, tall = {0};
    if (!frame_layout(&wide, 1920, 1080, &cfg) || !frame_layout(&tall, 1920, 1200, &cfg)) return 1;
    sim_init(&sim, &cfg, 1);
    const int frames = 4096;
    unsigned checksum = 0;
    double start = cpu_time();
    for (int i = 0; i < frames; i++) {
        struct frame *f = i % 2 ? &wide : &tall;
        sim_step(&sim, 1 / 160.0);
        scene_render(&sim, f);
        checksum += f->out_g[(f->rows / 2) * f->cols + f->cols / 2];
    }
    printf("%.3f %u\n", (cpu_time() - start) * 1e6 / frames, checksum);
    return 0;
}
