#ifndef WALLPAPER_CONTROL_H
#define WALLPAPER_CONTROL_H

#include <stdbool.h>

#define WALLPAPER_CONTROL_MAX_HELD 8
#define WALLPAPER_CONTROL_NAME_MAX 24

struct wallpaper_control {
    int fd; /* -1 for a standalone launch */
    bool paused, stopping;
    /* Paused by a governor (e.g. while the system is busy), apart from the user's pause. */
    bool auto_paused;
    /* Outputs not to animate (e.g. a laptop panel at zero brightness). */
    char held[WALLPAPER_CONTROL_MAX_HELD][WALLPAPER_CONTROL_NAME_MAX];
    int nheld;
    bool lock_supported, locked;
    bool lock_snap; /* "lock-now": jump straight to Lock mode */
};

/* An optional AF_UNIX datagram socket inherited from wallpaperctl. */
bool wallpaper_control_init(struct wallpaper_control *control, int fd);
void wallpaper_control_dispatch(struct wallpaper_control *control);
/* Whether "pause-output NAME" holds this output. */
bool wallpaper_control_output_held(const struct wallpaper_control *control, const char *name);

#endif
