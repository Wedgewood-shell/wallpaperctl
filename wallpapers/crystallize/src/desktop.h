#ifndef DESKTOP_H
#define DESKTOP_H

#include <poll.h>
#include <stdint.h>
#include <stdbool.h>

struct desktop;
struct sim;
struct wl_registry;

/* Two independent niri subscriptions: standard desktop state and the fork's live view. */
#define DESKTOP_FDS 2
struct desktop *desktop_connect(struct sim *sim, const char *socket_path);
void desktop_close(struct desktop *d);
void desktop_global(struct desktop *d, struct wl_registry *registry, uint32_t id,
                    const char *interface, uint32_t version);
void desktop_global_remove(struct desktop *d, uint32_t id);
void desktop_poll(struct desktop *d, struct pollfd p[DESKTOP_FDS]);
void desktop_dispatch(struct desktop *d, const struct pollfd p[DESKTOP_FDS], double now, bool animate);
/* Updates the activity level and finishes deferred, non-gesture turns. Returns
 * the poll timeout in milliseconds, or -1 if there's no pending turn. */
int desktop_tick(struct desktop *d, double now, bool animate);

#endif
