#include "desktop.h"
#include "scene.h"
#include "ext-idle-notify-v1-client.h"

#include <errno.h>
#include <json-c/json.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

struct stream {
    int fd;
    bool accepted;
    char *line;
    size_t used, capacity;
};

struct view {
    double position, drag_origin, flip_destination;
    bool valid, moving, dragging, flip_handled;
};

struct workspace {
    uint64_t id;
    int index;
    char output[128];
    struct view columns;
};

struct output_view {
    char name[128];
    struct view stack;
};

struct window {
    uint64_t id, workspace;
    int column;
    bool seen;
};

struct turn {
    double distance, due, last_view;
    uint64_t old_window;
};

struct activity_sensor {
    struct ext_idle_notification_v1 *proxy;
    bool idle;
};

struct desktop {
    struct sim *sim;
    struct stream streams[DESKTOP_FDS];
    struct workspace *workspaces;
    size_t nworkspaces;
    struct output_view *outputs;
    size_t noutputs, outputs_cap;
    struct window *windows;
    size_t nwindows, windows_cap;
    bool snapshot, failed;
    uint64_t workspace, focused_window;
    struct turn turns[DESKTOP_AXES];
    struct wl_seat *seat;
    struct ext_idle_notifier_v1 *notifier;
    uint32_t seat_id, notifier_id;
    struct activity_sensor sensors[2];
};

static int subscribe(const char *path, const char *request)
{
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    if (strlen(path) >= sizeof(addr.sun_path)) return -1;
    strcpy(addr.sun_path, path);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return -1;
    size_t size = strlen(request);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0 ||
        send(fd, request, size, MSG_NOSIGNAL) != (ssize_t)size) {
        close(fd);
        return -1;
    }
    return fd;
}

struct desktop *desktop_connect(struct sim *sim, const char *path)
{
    if (!path || !*path) return NULL;
    struct desktop *d = calloc(1, sizeof(*d));
    if (!d) return NULL;
    d->streams[0].fd = subscribe(path, "\"EventStream\"\n");
    if (d->streams[0].fd < 0) { free(d); return NULL; }
    d->streams[1].fd = subscribe(path, "\"ViewStream\"\n");
    d->sim = sim;
    sim_desktop_start(sim);
    return d;
}

static void stream_close(struct stream *s)
{
    if (s->fd >= 0) close(s->fd);
    free(s->line);
    *s = (struct stream){.fd = -1};
}

static void drop_sensors(struct desktop *d)
{
    for (int i = 0; i < 2; ++i) {
        if (d->sensors[i].proxy) ext_idle_notification_v1_destroy(d->sensors[i].proxy);
        d->sensors[i] = (struct activity_sensor){.idle = true};
    }
}

void desktop_close(struct desktop *d)
{
    if (!d) return;
    drop_sensors(d);
    if (d->notifier) ext_idle_notifier_v1_destroy(d->notifier);
    if (d->seat) wl_seat_destroy(d->seat);
    for (int i = 0; i < DESKTOP_FDS; ++i) stream_close(&d->streams[i]);
    free(d->workspaces);
    free(d->outputs);
    free(d->windows);
    sim_desktop_stop(d->sim);
    free(d);
}

static void idled(void *data, struct ext_idle_notification_v1 *proxy)
{
    (void)proxy;
    ((struct activity_sensor *)data)->idle = true;
}

static void resumed(void *data, struct ext_idle_notification_v1 *proxy)
{
    (void)proxy;
    ((struct activity_sensor *)data)->idle = false;
}

static const struct ext_idle_notification_v1_listener idle_listener = {idled, resumed};

void desktop_global(struct desktop *d, struct wl_registry *r, uint32_t id,
                    const char *interface, uint32_t version)
{
    if (!d || d->failed) return;
    if (!d->seat && !strcmp(interface, wl_seat_interface.name)) {
        d->seat = wl_registry_bind(r, id, &wl_seat_interface, 1);
        d->seat_id = id;
    } else if (!d->notifier && !strcmp(interface, ext_idle_notifier_v1_interface.name)) {
        d->notifier = wl_registry_bind(r, id, &ext_idle_notifier_v1_interface, version >= 2 ? 2 : 1);
        d->notifier_id = id;
    } else return;
    if (!d->seat || !d->notifier) return;
    /* Two activity windows give a low baseline for spaced taps and higher
     * charge for a steady stream of movement or fast typing. No input events
     * (key codes, pointer positions, etc.) are delivered to the wallpaper. */
    uint32_t timeouts[] = {125, 380};
    for (int i = 0; i < 2; ++i) {
        struct activity_sensor *s = &d->sensors[i];
        bool input_only = ext_idle_notifier_v1_get_version(d->notifier) >= 2;
        s->proxy = input_only ? ext_idle_notifier_v1_get_input_idle_notification(d->notifier, timeouts[i], d->seat)
                             : ext_idle_notifier_v1_get_idle_notification(d->notifier, timeouts[i], d->seat);
        if (s->proxy) ext_idle_notification_v1_add_listener(s->proxy, &idle_listener, s);
    }
}

void desktop_global_remove(struct desktop *d, uint32_t id)
{
    if (!d) return;
    if (d->seat && id == d->seat_id) {
        drop_sensors(d);
        wl_seat_destroy(d->seat);
        d->seat = NULL;
    }
    if (d->notifier && id == d->notifier_id) {
        drop_sensors(d);
        ext_idle_notifier_v1_destroy(d->notifier);
        d->notifier = NULL;
    }
}

static json_object *field(json_object *obj, const char *name)
{
    json_object *v = NULL;
    json_object_object_get_ex(obj, name, &v);
    return v;
}

static size_t array_length(json_object *v)
{
    return json_object_is_type(v, json_type_array) ? json_object_array_length(v) : 0;
}

static json_object *array_at(json_object *v, size_t index)
{
    return json_object_is_type(v, json_type_array) ? json_object_array_get_idx(v, index) : NULL;
}

static uint64_t id_of(json_object *obj, const char *name)
{
    return json_object_get_uint64(field(obj, name));
}

static struct workspace *find_workspace(const struct desktop *d, uint64_t id)
{
    for (size_t i = 0; i < d->nworkspaces; ++i)
        if (d->workspaces[i].id == id) return &d->workspaces[i];
    return NULL;
}

static struct window *find_window(const struct desktop *d, uint64_t id)
{
    for (size_t i = 0; i < d->nwindows; ++i)
        if (d->windows[i].id == id) return &d->windows[i];
    return NULL;
}

static void queue_turn(struct desktop *d, enum desktop_axis axis, int dir, double now, uint64_t old_window)
{
    struct turn *t = &d->turns[axis];
    if (!dir || (t->last_view && now - t->last_view < 0.085)) return;
    /* Give the live stream first refusal. Without it there is no reason to wait. */
    if (!t->due) t->due = now + (d->streams[1].fd >= 0 ? 0.095 : 0);
    t->distance += dir > 0 ? 1 : -1;
    t->old_window = old_window;
}

static void change_workspace(struct desktop *d, const struct workspace *old, const struct workspace *next,
                             double now, bool animate)
{
    uint64_t id = next ? next->id : 0;
    if (d->workspace == id) return;
    if (old && next && old->output[0] && !strcmp(old->output, next->output)) {
        if (animate) queue_turn(d, DESKTOP_WORKSPACES, (next->index > old->index) - (next->index < old->index), now, 0);
    } else {
        sim_desktop_ring_flip(d->sim, DESKTOP_WORKSPACES, FLIP_RELEASE, 0);
        d->turns[DESKTOP_WORKSPACES] = (struct turn){0};
    }
    sim_desktop_ring_flip(d->sim, DESKTOP_COLUMNS, FLIP_RELEASE, 0);
    d->turns[DESKTOP_COLUMNS] = (struct turn){0};
    d->workspace = id;
}

static void update_workspaces(struct desktop *d, json_object *values, double now, bool animate)
{
    size_t n = array_length(values);
    struct workspace *items = n ? calloc(n, sizeof(*items)) : NULL;
    if (n && !items) return;
    struct workspace *next = NULL;
    for (size_t i = 0; i < n; ++i) {
        json_object *v = array_at(values, i);
        const char *output = json_object_get_string(field(v, "output"));
        struct workspace *w = &items[i];
        w->id = id_of(v, "id");
        w->index = json_object_get_int(field(v, "idx"));
        if (output) snprintf(w->output, sizeof(w->output), "%s", output);
        struct workspace *old = find_workspace(d, w->id);
        if (old && !strcmp(w->output, old->output)) w->columns = old->columns;
        if (json_object_get_boolean(field(v, "is_focused"))) next = w;
    }
    change_workspace(d, find_workspace(d, d->workspace), next, now, animate);
    free(d->workspaces);
    d->workspaces = items;
    d->nworkspaces = n;
}

static int column_of(json_object *layout)
{
    json_object *pos = field(layout, "pos_in_scrolling_layout");
    return json_object_get_int(array_at(pos, 0));
}

static void focus_window(struct desktop *d, uint64_t id, double now, bool animate)
{
    if (id == d->focused_window) return;
    struct window *prev = find_window(d, d->focused_window), *next = find_window(d, id);
    if (animate && prev && next && prev->workspace && next->workspace == prev->workspace &&
        next->workspace == d->workspace && prev->column && next->column)
        queue_turn(d, DESKTOP_COLUMNS, (next->column > prev->column) - (next->column < prev->column), now, prev->id);
    d->focused_window = id;
}

static void update_window(struct desktop *d, json_object *value, double now, bool animate, bool snapshot)
{
    uint64_t id = id_of(value, "id");
    if (!id) return;
    struct window *w = find_window(d, id);
    bool opened = !w;
    if (!w) {
        if (d->nwindows == d->windows_cap) {
            size_t cap = d->windows_cap ? d->windows_cap * 2 : 16;
            struct window *items = realloc(d->windows, cap * sizeof(*items));
            if (!items) return;
            d->windows = items;
            d->windows_cap = cap;
        }
        w = &d->windows[d->nwindows++];
        sim_desktop_window(d->sim, id, true, d->snapshot && animate);
    }
    *w = (struct window){.id = id, .workspace = id_of(value, "workspace_id"), .seen = true,
                         .column = column_of(field(value, "layout"))};
    if (!snapshot && json_object_get_boolean(field(value, "is_focused")))
        focus_window(d, id, now, animate && !opened);
}

static void remove_window(struct desktop *d, struct window *w, bool animate)
{
    uint64_t id = w->id;
    sim_desktop_window(d->sim, id, false, animate);
    if (d->focused_window == id) d->focused_window = 0;
    /* The replacement focus reported just before a close isn't a shortcut. */
    struct turn *t = &d->turns[DESKTOP_COLUMNS];
    if (t->old_window == id) { t->due = 0; t->distance = 0; }
    *w = d->windows[--d->nwindows];
}

static void desktop_event(struct desktop *d, json_object *msg, double now, bool animate)
{
    json_object *v;
    if ((v = field(msg, "WorkspacesChanged"))) {
        update_workspaces(d, field(v, "workspaces"), now, animate);
    } else if ((v = field(msg, "WorkspaceActivated"))) {
        if (json_object_get_boolean(field(v, "focused")))
            change_workspace(d, find_workspace(d, d->workspace), find_workspace(d, id_of(v, "id")), now, animate);
    } else if ((v = field(msg, "WindowsChanged"))) {
        for (size_t i = 0; i < d->nwindows; ++i) d->windows[i].seen = false;
        json_object *values = field(v, "windows");
        d->focused_window = 0;
        for (size_t i = 0; i < array_length(values); ++i) {
            json_object *w = array_at(values, i);
            update_window(d, w, now, animate, true);
            if (json_object_get_boolean(field(w, "is_focused"))) d->focused_window = id_of(w, "id");
        }
        for (size_t i = 0; i < d->nwindows; ) {
            if (!d->windows[i].seen) remove_window(d, &d->windows[i], animate && d->snapshot);
            else ++i;
        }
        d->snapshot = true;
    } else if ((v = field(msg, "WindowOpenedOrChanged"))) {
        update_window(d, field(v, "window"), now, animate, false);
    } else if ((v = field(msg, "WindowClosed"))) {
        struct window *w = find_window(d, id_of(v, "id"));
        if (w) remove_window(d, w, animate);
    } else if ((v = field(msg, "WindowFocusChanged"))) {
        focus_window(d, id_of(v, "id"), now, animate);
    } else if ((v = field(msg, "WindowLayoutsChanged"))) {
        json_object *changes = field(v, "changes");
        for (size_t i = 0; i < array_length(changes); ++i) {
            json_object *change = array_at(changes, i);
            struct window *w = find_window(d, json_object_get_uint64(array_at(change, 0)));
            if (w) w->column = column_of(array_at(change, 1));
        }
    }
}

static struct view *stack_view(struct desktop *d, const char *name)
{
    if (!name || strlen(name) >= sizeof(d->outputs[0].name)) return NULL;
    for (size_t i = 0; i < d->noutputs; ++i)
        if (!strcmp(name, d->outputs[i].name)) return &d->outputs[i].stack;
    if (d->noutputs == d->outputs_cap) {
        size_t cap = d->outputs_cap ? d->outputs_cap * 2 : 4;
        struct output_view *items = realloc(d->outputs, cap * sizeof(*items));
        if (!items) return NULL;
        d->outputs = items;
        d->outputs_cap = cap;
    }
    struct output_view *out = &d->outputs[d->noutputs++];
    *out = (struct output_view){0};
    strcpy(out->name, name);
    return &out->stack;
}

static void view_event(struct desktop *d, json_object *msg, double now, bool animate)
{
    struct workspace *active = find_workspace(d, d->workspace);
    struct view *view;
    enum desktop_axis axis;
    bool relevant;
    double destination = NAN;
    json_object *v;
    if ((v = field(msg, "WorkspaceViewChanged"))) {
        axis = DESKTOP_WORKSPACES;
        const char *output = json_object_get_string(field(v, "output"));
        view = stack_view(d, output);
        relevant = active && output && !strcmp(active->output, output);
        const struct workspace *target = find_workspace(d, id_of(v, "target_workspace_id"));
        if (target) destination = target->index - 1;
    } else if ((v = field(msg, "ColumnViewChanged"))) {
        axis = DESKTOP_COLUMNS;
        struct workspace *w = find_workspace(d, id_of(v, "workspace_id"));
        view = w ? &w->columns : NULL;
        json_object *target = field(v, "target_column");
        relevant = w && w == active && target;
        if (target) destination = json_object_get_double(target);
    } else return;
    if (!view) return;
    const char *driver = json_object_get_string(field(v, "driver"));
    double pos = json_object_get_double(field(v, "position"));
    if (!driver || !isfinite(pos)) return;
    bool gesture = !strcmp(driver, "Gesture");
    bool moving = gesture || !strcmp(driver, "Animation");
    double delta = pos - view->position;
    if (animate && relevant && view->valid) {
        bool claimed = false, was_dragging = view->dragging;
        if (gesture) {
            if (!view->dragging) view->drag_origin = view->position;
            sim_desktop_ring_flip(d->sim, axis, FLIP_DRAG, pos - view->drag_origin);
            view->dragging = true;
            view->flip_handled = false;
            claimed = true;
        } else if (view->dragging) {
            if (!isfinite(destination)) destination = round(pos);
            double distance = destination - round(view->drag_origin);
            sim_desktop_ring_flip(d->sim, axis, FLIP_RELEASE, (distance > 0) - (distance < 0));
            view->dragging = false;
            view->flip_destination = destination;
            view->flip_handled = moving;
            claimed = true;
        } else if (moving) {
            if (!view->moving) view->flip_handled = false;
            if (!isfinite(destination) && fabs(delta) > 0.0001 && !view->flip_handled)
                destination = round(view->position) + copysign(1, delta);
            double origin = view->flip_handled ? view->flip_destination : round(view->position);
            if (isfinite(destination) && destination != origin) {
                sim_desktop_ring_flip(d->sim, axis, FLIP_SHORTCUT, 0);
                view->flip_destination = destination;
                view->flip_handled = claimed = true;
            }
        }
        /* Only direct finger movement uses the gem's fast tracking. The
         * rendered animation still sets its target, but the gem turns slower. */
        if ((view->moving || moving) && (fabs(delta) > 0.0001 || was_dragging != gesture)) {
            sim_desktop_motion(d->sim, axis, delta, gesture);
            claimed = true;
        }
        if (claimed) d->turns[axis] = (struct turn){.last_view = now};
    } else {
        view->dragging = false;
        view->flip_handled = false;
    }
    view->position = pos;
    view->valid = true;
    view->moving = moving;
}

static bool stream_read(struct desktop *d, int index, double now, bool animate)
{
    struct stream *s = &d->streams[index];
    char buf[8192];
    /* Bound both per-dispatch work and the maximum incomplete JSON line. */
    for (int read_count = 0; read_count < 16; ++read_count) {
        ssize_t n = read(s->fd, buf, sizeof(buf));
        if (n < 0) return errno == EAGAIN || errno == EINTR;
        if (!n) return false;
        for (char *p = buf; p < buf + n; ) {
            char *end = memchr(p, '\n', buf + n - p);
            size_t len = (end ? end : buf + n) - p;
            size_t need = s->used + len + 1;
            if (need > 4 * 1024 * 1024) return false;
            if (need > s->capacity) {
                size_t cap = s->capacity ? s->capacity : 256;
                while (cap < need) cap *= 2;
                char *line = realloc(s->line, cap);
                if (!line) return false;
                s->line = line;
                s->capacity = cap;
            }
            memcpy(s->line + s->used, p, len);
            s->used += len;
            if (!end) break;
            s->line[s->used] = '\0';
            s->used = 0;
            json_object *msg = json_tokener_parse(s->line);
            if (!s->accepted) s->accepted = field(msg, "Ok") != NULL;
            else if (index == 0) desktop_event(d, msg, now, animate);
            else view_event(d, msg, now, animate);
            json_object_put(msg);
            if (!s->accepted) return false;
            p = end + 1;
        }
    }
    return true;
}

void desktop_poll(struct desktop *d, struct pollfd p[DESKTOP_FDS])
{
    for (int i = 0; i < DESKTOP_FDS; ++i)
        p[i] = (struct pollfd){.fd = d && (i == 0 || d->snapshot) ? d->streams[i].fd : -1, .events = POLLIN};
}

void desktop_dispatch(struct desktop *d, const struct pollfd p[DESKTOP_FDS], double now, bool animate)
{
    if (!d || d->failed) return;
    for (int i = 0; i < DESKTOP_FDS; ++i) {
        if (!p[i].revents) continue;
        if ((p[i].revents & POLLIN) && stream_read(d, i, now, animate)) continue;
        stream_close(&d->streams[i]);
        if (i == 0) {
            /* The state stream is authoritative. Don't leave a stale count. */
            stream_close(&d->streams[1]);
            drop_sensors(d);
            sim_desktop_stop(d->sim);
            d->failed = true;
            return;
        }
        for (int axis = 0; axis < DESKTOP_AXES; ++axis)
            sim_desktop_ring_flip(d->sim, axis, FLIP_RELEASE, 0);
    }
}

int desktop_tick(struct desktop *d, double now, bool animate)
{
    if (!d || d->failed) return -1;
    int timeout = -1;
    for (int i = 0; i < DESKTOP_AXES; ++i) {
        struct turn *t = &d->turns[i];
        if (!animate) { *t = (struct turn){0}; continue; }
        if (!t->due) continue;
        if (now >= t->due) {
            if (t->distance) {
                sim_desktop_motion(d->sim, i, t->distance, false);
                sim_desktop_ring_flip(d->sim, i, FLIP_SHORTCUT, 0);
            }
            t->due = t->distance = 0;
        } else {
            int wait = (int)ceil((t->due - now) * 1000);
            if (timeout < 0 || wait < timeout) timeout = wait;
        }
    }
    float input = 0;
    if (animate && d->sensors[0].proxy && !d->sensors[0].idle) input += 0.75f;
    if (animate && d->sensors[1].proxy && !d->sensors[1].idle) input += 0.25f;
    d->sim->desktop.input = input;
    return timeout;
}
