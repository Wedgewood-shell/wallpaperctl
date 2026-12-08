#include "desktop.h"
#include "scene.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static struct sim sim;
static struct desktop *desktop;
static int ipc[2];
static double tick = 10;

static void consume(bool animate)
{
    struct pollfd fds[DESKTOP_FDS];
    desktop_poll(desktop, fds);
    assert(poll(fds, DESKTOP_FDS, 0) > 0);
    desktop_dispatch(desktop, fds, tick, animate);
    desktop_tick(desktop, tick, animate);
    tick += 0.016;
}

static void send_line(int stream, const char *data)
{
    assert(write(ipc[stream], data, strlen(data)) == (ssize_t)strlen(data));
}

static void event(int stream, const char *data)
{
    send_line(stream, data);
    consume(true);
}

int main(void)
{
    char tmp[] = "/tmp/crystallize-ipc-XXXXXX";
    assert(mkdtemp(tmp));
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s/socket", tmp);
    int server = socket(AF_UNIX, SOCK_STREAM, 0);
    assert(server >= 0);
    assert(bind(server, (struct sockaddr *)&addr, sizeof(addr)) == 0);
    assert(listen(server, 2) == 0);
    struct settings cfg;
    settings_default(&cfg);
    sim_init(&sim, &cfg, 5);
    desktop = desktop_connect(&sim, addr.sun_path);
    assert(desktop);
    for (int i = 0; i < 2; ++i) {
        ipc[i] = accept(server, NULL, NULL);
        assert(ipc[i] >= 0);
        char request[32] = {0};
        assert(read(ipc[i], request, sizeof(request) - 1) > 0);
        assert(!strcmp(request, i == 0 ? "\"EventStream\"\n" : "\"ViewStream\"\n"));
    }
    close(server);
    assert(unlink(addr.sun_path) == 0);
    assert(rmdir(tmp) == 0);

    event(0, "{\"Ok\":\"Handled\"}\n{\"WorkspacesChanged\":{\"workspaces\":["
             "{\"id\":1,\"idx\":1,\"output\":\"DP-1\",\"is_focused\":true},"
             "{\"id\":2,\"idx\":2,\"output\":\"DP-1\"}]}}\n{\"WindowsCha");
    assert(sim.desktop.count == 0);
    event(0, "nged\":{\"windows\":["
             "{\"id\":11,\"workspace_id\":1,\"is_focused\":true,\"layout\":{\"pos_in_scrolling_layout\":[1,1]}},"
             "{\"id\":12,\"workspace_id\":1,\"layout\":{\"pos_in_scrolling_layout\":[2,1]}}]}}\n");
    assert(sim.desktop.count == 2 && !sim.desktop.windows[0].pending && !sim.desktop.windows[1].pending);
    event(0, "{\"WindowOpenedOrChanged\":{\"window\":{\"id\":13,\"workspace_id\":2}}}\n");
    assert(sim.desktop.count == 3 && sim.desktop.windows[2].pending);
    event(0, "{\"WindowOpenedOrChanged\":{\"window\":{\"id\":13,\"title\":\"renamed\",\"workspace_id\":1}}}\n");
    assert(sim.desktop.count == 3);
    event(0, "{\"WindowClosed\":{\"id\":13}}\n");
    assert(sim.desktop.count == 2);
    send_line(0, "{\"WindowOpenedOrChanged\":{\"window\":{\"id\":14,\"workspace_id\":2}}}\n");
    consume(false);
    assert(sim.desktop.count == 3 && !sim.desktop.windows[2].pending);
    event(0, "{\"WindowClosed\":{\"id\":14}}\n");
    assert(sim.desktop.count == 2 && sim.desktop.ndepartures == 1);
    sim_desktop_quiet(&sim);

    event(1, "{\"Ok\":\"Handled\"}\n"
             "{\"WorkspaceViewChanged\":{\"output\":\"DP-1\",\"position\":0,\"driver\":\"Idle\"}}\n"
             "{\"ColumnViewChanged\":{\"workspace_id\":1,\"position\":0,\"driver\":\"Idle\",\"target_column\":0}}\n");
    event(1, "{\"ColumnViewChanged\":{\"workspace_id\":1,\"position\":0.3,\"driver\":\"Gesture\",\"target_column\":0}}\n");
    struct desktop_turn *col = &sim.desktop.turn[DESKTOP_COLUMNS];
    struct ring_flip *col_flip = &sim.desktop.flip[DESKTOP_COLUMNS];
    assert(col->tracking && col->target < -0.9);
    assert(col_flip->dragging && fabs(col_flip->progress - 0.3) < 0.001);
    event(0, "{\"WindowFocusChanged\":{\"id\":12}}\n");
    event(1, "{\"ColumnViewChanged\":{\"workspace_id\":1,\"position\":1.1,\"driver\":\"Animation\",\"target_column\":1}}\n");
    assert(!col_flip->dragging && col_flip->target == 1);
    event(1, "{\"ColumnViewChanged\":{\"workspace_id\":1,\"position\":0.99,\"driver\":\"Animation\",\"target_column\":1}}\n");
    assert(col_flip->target == 1 && col_flip->queued == 0 && fabs(col_flip->progress - 0.3) < 0.001);
    event(1, "{\"ColumnViewChanged\":{\"workspace_id\":1,\"position\":1,\"driver\":\"Idle\",\"target_column\":1}}\n");
    desktop_tick(desktop, tick + 0.2, true);
    assert(!col->tracking && fabs(col->target + acos(-1)) < 0.001);  /* slow settling, not twice */
    assert(col_flip->queued == 0);

    event(1, "{\"WorkspaceViewChanged\":{\"output\":\"DP-1\",\"position\":-0.2,\"driver\":\"Gesture\"}}\n");
    struct desktop_turn *ws = &sim.desktop.turn[DESKTOP_WORKSPACES];
    assert(ws->tracking && ws->target > 1);
    event(1, "{\"WorkspaceViewChanged\":{\"output\":\"DP-1\",\"position\":0,\"driver\":\"Idle\"}}\n");
    struct ring_flip *ws_flip = &sim.desktop.flip[DESKTOP_WORKSPACES];
    assert(fabs(ws->target) < 0.001);  /* gesture cancelled */
    assert(!ws_flip->dragging && ws_flip->target == 0);

    close(ipc[1]);
    consume(true);
    assert(sim.desktop.enabled);  /* stock niri fallback */
    tick += 1;
    event(0, "{\"WindowFocusChanged\":{\"id\":11}}\n");
    assert(!col->tracking && fabs(col->target) < 0.001);
    event(0, "{\"WorkspaceActivated\":{\"id\":2,\"focused\":true}}\n");
    assert(!ws->tracking && ws->target < -6);
    assert(col_flip->queued == 1 && ws_flip->queued == 1);  /* stock shortcuts */
    close(ipc[0]);
    consume(true);
    assert(!sim.desktop.enabled && sim.desktop.count == 0);
    desktop_close(desktop);
    puts("niri IPC: split snapshots, open/update/close, swipe reversals, shortcut deduplication and fallback");
}
