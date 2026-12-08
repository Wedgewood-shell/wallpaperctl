#ifndef AUDIO_H
#define AUDIO_H

/* Listens to the default output device's monitor through PipeWire and
 * reports bass kicks. Audio is analyzed in memory and never stored. */

#include <stdbool.h>

#define AUDIO_MAX_KICKS 16

struct audio;

struct audio_state {
    bool active;            /* audible output within the last second */
    float bass;             /* bass level relative to the loudest recent kick, 0..1 */
    int kicks;              /* kicks detected since the previous poll */
    float strength[AUDIO_MAX_KICKS];
};

/* Returns NULL (and prints why) if PipeWire is unavailable. */
struct audio *audio_start(void);
void audio_poll(struct audio *a, struct audio_state *out);
void audio_stop(struct audio *a);
/* Stops or restarts capture, e.g. while no output animates. */
void audio_set_active(struct audio *a, bool active);

#endif
