#include "wallpaper_control.h"

#include <fcntl.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>

bool wallpaper_control_init(struct wallpaper_control *control, int fd)
{
    *control = (struct wallpaper_control){.fd = -1};
    if (fd < 0) return true;
    struct sockaddr_un addr;
    socklen_t len = sizeof(addr);
    if (getsockname(fd, (struct sockaddr *)&addr, &len) < 0 || addr.sun_family != AF_UNIX)
        return false;
    int type;
    len = sizeof(type);
    if (getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &len) < 0 || type != SOCK_DGRAM)
        return false;
    if (fcntl(fd, F_SETFD, FD_CLOEXEC) < 0) return false;
    control->fd = fd;
    return true;
}

bool wallpaper_control_output_held(const struct wallpaper_control *control, const char *name)
{
    if (!name) return false;
    for (int i = 0; i < control->nheld; ++i)
        if (strcmp(control->held[i], name) == 0) return true;
    return false;
}

static bool hold_output(struct wallpaper_control *control, const char *name, bool hold)
{
    if (!*name || strlen(name) >= WALLPAPER_CONTROL_NAME_MAX) return false;
    for (int i = 0; i < control->nheld; ++i) {
        if (strcmp(control->held[i], name) != 0) continue;
        if (!hold) {
            memmove(control->held[i], control->held[i + 1],
                    sizeof(control->held[0]) * (size_t)(control->nheld - i - 1));
            --control->nheld;
        }
        return true;
    }
    if (!hold) return true;
    if (control->nheld == WALLPAPER_CONTROL_MAX_HELD) return false;
    strcpy(control->held[control->nheld++], name);
    return true;
}

/* Keep IPC nonblocking: a client going away must not stall rendering. */
void wallpaper_control_dispatch(struct wallpaper_control *control)
{
    struct sockaddr_un peer;
    socklen_t len = sizeof(peer);
    char buf[64];
    ssize_t n = recvfrom(control->fd, buf, sizeof(buf), MSG_DONTWAIT,
                         (struct sockaddr *)&peer, &len);
    if (n <= 0 || (size_t)n >= sizeof(buf)) return;
    buf[n] = '\0';
    bool known = true;
    if (strcmp(buf, "pause") == 0) control->paused = true;
    else if (strcmp(buf, "resume") == 0) control->paused = false;
    else if (strcmp(buf, "toggle") == 0) control->paused = !control->paused;
    else if (strcmp(buf, "stop") == 0) control->stopping = true;
    else if (strcmp(buf, "auto-pause") == 0) control->auto_paused = true;
    else if (strcmp(buf, "auto-resume") == 0) control->auto_paused = false;
    else if (strncmp(buf, "pause-output ", 13) == 0) known = hold_output(control, buf + 13, true);
    else if (strncmp(buf, "resume-output ", 14) == 0) known = hold_output(control, buf + 14, false);
    else if (control->lock_supported && strcmp(buf, "lock") == 0) control->locked = true;
    else if (control->lock_supported && strcmp(buf, "unlock") == 0) control->locked = false;
    else if (control->lock_supported && strcmp(buf, "lock-now") == 0) control->locked = control->lock_snap = true;
    else if (strcmp(buf, "status") != 0) known = false;
    const char *reply = !known ? "error" : control->stopping ? "stopping" :
                        control->locked ? (control->paused ? "locked-paused" :
                                           control->auto_paused ? "locked-auto-paused" : "locked") :
                        control->paused ? "paused" : control->auto_paused ? "auto-paused" : "running";
    sendto(control->fd, reply, strlen(reply), MSG_DONTWAIT, (struct sockaddr *)&peer, len);
}
