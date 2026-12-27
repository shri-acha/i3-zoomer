# Changelog

## 0.3.0 (2026-12-27)
- MIT license, Makefile with `install`, `--help` / `--version`.
- Press `Esc` while zoomed to leave zoom.
- Multi-monitor: only the monitor under the pointer zooms (RandR 1.5 monitors, overlap-safe); others stay live at 1×.
- Headless multi-monitor test (`tests/multimonitor.sh`) run in CI.
- Release binaries are built and published by GitHub Actions.
- Renamed the program from `izoom` to `i3-zoomer` (binary, release asset and signals: `pkill -USR1 i3-zoomer`).
- Removed the obsolete `izoom-toggle` script.

## 0.2 (2026-12-27)
- Fixed a black flash when a pinch starts (the overlay now goes up before windows are redirected).
- Zooming out paints an exact 1x frame before giving the screen back.

## 0.1 (2026-12-27)
- First release: full-screen pinch-to-zoom, proportional pointer tracking, watchdog, single-instance lock.
