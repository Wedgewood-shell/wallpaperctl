# Dynamic wallpapers for Wayland

A collection of standalone wallpaper binaries. Each wallpaper owns its source,
assets, tests, and optional modules under `wallpapers/`.

| Wallpaper | Build | Binary |
| --- | --- | --- |
| [Crystallize](wallpapers/crystallize/README.md) | `make crystallize` (included in `make`) | `build/crystallize` |
| ↳ [Music module](wallpapers/crystallize/modules/music/README.md) | `make music` | `build/crystal-analyze`, `build/crystallize-music` |

Run commands from this directory. `make check` tests the base wallpaper;
`make check-music` tests the optional video path. The base build keeps live
PipeWire kick detection, but needs no song-analysis dependencies or models.

## Set and control the wallpaper

From the collection root, in a Wayland session with `wlr-layer-shell` support
(such as niri), build and set a wallpaper. `wallpaperctl` requires Python 3.

```sh
make
./wallpaperctl list
./wallpaperctl set crystallize
```

| Command | What it does |
| --- | --- |
| `./wallpaperctl list` | List available wallpapers and flag any that aren't built. |
| `./wallpaperctl set NAME [OPTIONS]` | Start the named wallpaper and replace the one previously started by `wallpaperctl` on this Wayland display. |
| `./wallpaperctl pause` | Freeze the animation, leaving the last frame visible. Display changes are still handled. |
| `./wallpaperctl resume` | Continue from the frozen frame without catching up on elapsed time or replaying kicks detected while paused. |
| `./wallpaperctl toggle` | Switch between paused and running. |
| `./wallpaperctl lock` / `./wallpaperctl unlock` | Switch a supported wallpaper between its visual Lock and Normal modes. This does not lock the session. |
| `./wallpaperctl lock-now` | Switch to Lock mode at once, without the animation (for example, when locking as the lid closes). |
| `./wallpaperctl auto-pause` / `./wallpaperctl auto-resume` | Pause for a governor, separately from `pause`: `resume` does not undo it. |
| `./wallpaperctl pause-output NAME` / `./wallpaperctl resume-output NAME` | Stop or restart the animation on one output, such as `eDP-1`; the others keep animating. |
| `./wallpaperctl status` | Show the managed wallpaper and its current state. |
| `./wallpaperctl stop` | Stop the managed wallpaper and remove it from the desktop. |

Crystallize uses all outputs by default. Options after the wallpaper name go
straight to its binary. For example, run it on one output without live audio:

```sh
niri msg outputs
./wallpaperctl set crystallize --output eDP-1 --no-audio
```

The CLI does **not** manage wallpaper instances launched separately. If one
is already running, stop it with its original launcher before using `set`.
`status` reporting “No managed wallpaper running” only means nothing was
started by `wallpaperctl` on this display. No autostart or niri configuration
is installed. If a launch fails, the CLI reports the per-session log path.

To start Crystallize already in Lock mode, use `./wallpaperctl set crystallize --lock-mode`.
See [Crystallize’s Lock mode](wallpapers/crystallize/README.md#lock-mode) for a
standalone launch and preview.

## Pause when it isn't worth animating

While nothing animates (paused, automatically paused, or every output held), Crystallize stops
its simulation and audio capture too.

- **Hidden by a window.** With the [niri fork](https://github.com/Wedgewood-shell/desktop)'s
  `idle-when-hidden` layer rule, niri sends the wallpaper no frames while nothing of it is
  visible (behind a fullscreen window, or an opaque maximized one), so it stops rendering:

  ```kdl
  layer-rule {
      match namespace="^niri-wallpaper-renderer$" layer="background"
      idle-when-hidden true
  }
  ```

- **Busy, or a dark panel.** `./wallpaper-governor` runs in the session and pauses the
  wallpaper (`auto-pause`) while CPU or GPU load, excluding the wallpaper's and niri's own
  share, stays above 80% for 3 s, until both stay below 50% for 10 s. With the laptop panel at
  zero brightness, it holds that output only (`pause-output`). With the lid closed while
  docked, niri turns the panel off, so the wallpaper renders only on the other monitors. Start
  it with the session, e.g. `spawn-at-startup "/path/to/wallpaper-governor"` in niri.

New wallpapers can use the collection’s `common/wallpaper_control` helper:
accept the inherited `--control-fd`, integrate control messages with the event
loop, and register the executable in `wallpaperctl`.

Existing desktop launchers can still use `build/niri-wallpaper-renderer`, an
alias for `build/crystallize`. For offline `--render-video`, use
`build/crystallize-music` instead. `make clean` removes compiled outputs without
removing renders or analysis data under `build/`.

## Credits

Crystallize is adapted from **ASCII Lightning Crystal** (Wallpaper Engine Workshop item
`3802595109`) by [ReZackkk](https://steamcommunity.com/id/ReZackkk), the original artist:
its scene, simulation and look are ported from their wallpaper. Glyphs use JetBrains Mono
(SIL Open Font License 1.1, see `wallpapers/crystallize/assets/OFL.txt`).
