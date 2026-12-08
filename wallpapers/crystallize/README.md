# Crystallize

A standalone Wayland wallpaper that renders **ASCII Lightning Crystal**
(Wallpaper Engine Workshop item `3802595109`), by the original artist
[ReZackkk](https://steamcommunity.com/id/ReZackkk), natively. No browser, video file,
libmpv, or Workshop files are needed at runtime.

`src/scene.c` is a C port of the wallpaper's own canvas code: the same crystal,
torus rings, shards, motes and star field; the same character-grid rasterizer,
lighting, Bayer dithering and glyph/tint selection; the same strike, arc and
crackle lightning simulation; and the same two-pass box-blur glow with core
halo. The GPU only does the final canvas steps: the radial background, the
glow upscale, the glyph atlas blit and the page's vignette.

Settings match the Wallpaper Engine reference recording: strike rate 7, spin
35, size 100, small symbols, glow 60, shake on. The accent defaults to the
Wedgewood blue from the Kitty palette (`#8698DF`); `--accent 2e8cf5` gives the
original wallpaper's blue.

Glyphs use JetBrains Mono, bundled with the original wallpaper and embedded in
the binary (SIL Open Font License 1.1, see `assets/OFL.txt`).

## Build and run

Requires GCC 15+ or another C23 compiler with `#embed`, `make`, `pkg-config`,
`wayland-scanner`, Wayland client and EGL libraries, `wayland-protocols`
(including fractional scale v1), EGL 1.5, OpenGL ES 3, FreeType (built with
Brotli, for WOFF2), and libpng.

```sh
make
make check
```

Generate a still without touching the desktop (requires Mesa surfaceless EGL).
Previews use a fixed random seed and simulate at 60 Hz up to the given time:

```sh
./build/crystallize --preview build/crystal.png 1920 1080 2.5
./build/crystallize --preview build/original-blue.png 1920 1080 2.5 --accent 2e8cf5
```

To set Crystallize as your desktop wallpaper, run `./wallpaperctl set crystallize`
from the collection root. See the [wallpaperctl command reference](../../README.md#set-and-control-the-wallpaper)
for pause, resume, and per-output setup.

For foreground testing, run `./build/crystallize` directly and stop it with
Ctrl+C. Direct launches are not managed by `wallpaperctl`. Stop any other
background client first; stacking order on the same background layer is not
guaranteed.

## Lock mode

Crystallize eases into a quieter layout: the enlarged gem is cropped into the
lower-right corner, and the three rings flatten into slow, screen-plane
orbits. The smaller crystals, orbiting dots, and background stars stay visible
and move more slowly with the glow. Lightning is muted. Returning to Normal mode reverses the transition without jumping.

```sh
./wallpaperctl lock
./wallpaperctl unlock
# Start with the Lock layout already in place:
./wallpaperctl set crystallize --lock-mode
# Standalone foreground launch and headless preview:
./build/crystallize --lock-mode
./build/crystallize --preview build/crystallize-lock.png 1280 720 5 --lock-mode
```

This is a visual mode only. It does not lock the session or integrate with a
locker or greeter. If animation is paused, the requested transition starts
when you resume.

## Implementation

- One simulation is shared by all outputs and advanced to each frame's time,
  with steps capped at 0.1 s as in the original. Each output lays out its own
  character grid from its buffer size, like the original `layout()`.
- The GLES renderer uploads the glow as a small RGBA texture and batches glyphs
  as instanced quads. Each output caches a JetBrains Mono atlas for its cell
  size: regular, bold and blurred-bold shadow channels, matching the canvas
  atlas (bold for bright tints, `shadowBlur` for the brightest).
- The Wayland client uses a click-through `wlr-layer-shell` background surface
  per output, supports fractional scale, and draws when the compositor issues a
  frame callback; there is no configurable FPS policy yet.
- `make check` checks layouts at varied sizes, deterministic rendering for a
  fixed seed, the strike rate over a simulated two minutes, and the graphics
  path with a headless PNG preview.
- `make bench-scene` reports CPU microseconds per simulation step plus scene
  render and a checksum, alternating 1920×1080 and 1920×1200 grids. It excludes
  GL uploads, presentation, and the compositor.

The live wallpaper does not react to audio: lightning strikes follow the
original's timer. Music reactions (kicks, drops, melody) come from the offline
analysis of the [music module](modules/music/README.md). Not ported:
Wallpaper Engine's audio listener, drag to rotate, click to strike, zoom, and
the original's automatic cell-size increase on slow machines.

## Modules

- [Music](modules/music/README.md): optional offline song analysis and video export.
