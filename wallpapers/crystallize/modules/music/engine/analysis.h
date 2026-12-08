#ifndef ANALYSIS_H
#define ANALYSIS_H

#include <stdbool.h>
#include <stdio.h>

#include "stages.h"

/* Inputs at the analysis rate (44.1 kHz mono). */
struct inputs {
    const float *mix;
    size_t n;
    float *stems[NSTEMS];
    const struct beats *beats;
    const struct mood *mood;
    const struct pitch *pitch;
    double lufs;   /* integrated loudness of the stereo mix */
};

/* Features, structure and the renderer's music track (see
 * tools/analysis/export_music.py for the format). */
bool analysis_write(const struct inputs *in, FILE *music, FILE *json, bool verbose);

#endif
