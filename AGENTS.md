# Agent notes

Dynamic Wayland wallpapers (Crystallize), their control CLI (`wallpaperctl`), and the
`wallpaper-governor`. Used with the Wedgewood niri fork
([Wedgewood-shell/desktop](https://github.com/Wedgewood-shell/desktop)).

## Repository

- **This repository uses Git's SHA-256 object format**, not SHA-1: it was created with
  `git init --object-format=sha256`, and the GitHub remote
  (`git@github.com:Wedgewood-shell/wallpaperctl.git`) is a SHA-256 repository (GitHub's
  public preview). Object IDs are 64 hex characters. Use Git 2.30 or later, and check that
  any other tooling (libgit2, scripts that parse commit IDs) supports SHA-256. A repository's
  hash algorithm cannot be changed, so a SHA-1 clone or mirror cannot push here.
- Never commit `build/`, `models/` or the analysis virtualenv (see `.gitignore`); they are
  large and generated or downloaded.

## Layout

- `wallpaperctl`: starts one managed wallpaper per Wayland display and sends it control
  datagrams (`pause`, `resume`, `lock`, `lock-now`, `auto-pause`, `pause-output NAME`, …).
- `common/wallpaper_control.[ch]`: the control protocol every wallpaper shares. A new command
  needs both sides: the parser here, the wallpaper's handling, and `wallpaperctl`'s subcommand.
- `wallpaper-governor`: pauses the wallpaper while the system is busy and holds the laptop
  panel's output at zero brightness. Its pauses are separate from the user's `pause`.
- `wallpapers/crystallize/`: the wallpaper. It renders only on frame callbacks; while nothing
  animates, the simulation stops. The live wallpaper does not react to audio; music
  reactions come only from the offline music module's analysis (`sim_music`).

## Build and check

```sh
make            # build/crystallize
make check      # scene tests
```

The wallpaper and governor are started from the niri config in the user's dotfiles
(`~/Projects/dotfiles/niri/config.kdl`); a running wallpaper keeps its old binary until
`./wallpaperctl set crystallize` restarts it.
