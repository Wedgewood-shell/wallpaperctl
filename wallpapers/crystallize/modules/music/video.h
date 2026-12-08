#ifndef VIDEO_H
#define VIDEO_H

#include <stdbool.h>

#include "scene.h"

/* Renders the scene driven by a music track (tools/analysis/export_music.py)
 * and writes raw RGBA frames, bottom row first, to stdout. */
bool render_video(const char *music_path, int width, int height, int fps, const struct settings *cfg);

#endif
