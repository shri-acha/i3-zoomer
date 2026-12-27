# Changelog

## 0.5.0 (2026-12-27)
- Wayland support for Hyprland (IPC `cursor:zoom_factor`), GNOME (screen magnifier) and KDE Plasma (KWin zoom over D-Bus). Pinch gestures come from `libinput debug-events`; the backend is detected automatically or chosen with `-b`.
- X11: browsers no longer zoom along with the screen. The pinch grab now also covers the touchpad device itself, not just the master pointer.
- `SIGHUP` resets the zoom to 1×.

## 0.4.0 (2026-12-27)
- `-m super|alt|ctrl|shift`: only zoom on modifier+pinch, so plain pinches reach apps again.
- Escape is observed instead of grabbed: it leaves zoom and still reaches the focused app.
- Redraws only when something changes and wakes instantly on pointer motion; still screens cost 0% CPU even while zoomed.
- Redraw rate follows the monitor refresh rate (was a fixed 60 fps); `-r` still overrides it.
- Keyboard zoom steps and Escape animate smoothly (pinch stays 1:1).
- `-s` for smooth (bilinear) scaling.
- Pointer warps (e.g. i3 focus changes) are tracked.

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
