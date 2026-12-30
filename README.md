# i3-zoomer

## DEMO


https://github.com/user-attachments/assets/4e28f60f-c1ad-4106-87dc-7ec015e0c02b



**Full-screen live pinch-to-zoom for Linux.** Pinch out on your touchpad and the whole screen zooms around the pointer, like on macOS. Pinch in and it goes back. On X11 it works with i3 and other window managers that don't come with a compositor. On Wayland it works with Hyprland, GNOME and KDE Plasma.

- **Live:** videos, terminals and scrolling all keep updating while you're zoomed in.
- **Precise:** the zoom tracks the pointer proportionally, so the pixel under the cursor is always the real one. Clicks land exactly where you see them.
- **Multi-monitor aware:** only the monitor under the pointer zooms, the others stay live at 1×, and the zoom follows the pointer across monitors.
- **Fast:** XRender does the scaling inside the X server, and i3-zoomer redraws only when the pointer moves, the zoom changes or a window updates.
- **Zero cost when idle:** when you're not zoomed, nothing is redirected and i3-zoomer sleeps. While zoomed it redraws only when something changes (pointer motion wakes it instantly), at your monitor's refresh rate, so a still screen costs 0% CPU even when zoomed.
- **One file:** a single C file of about 900 lines, with no library dependencies in the static build (Wayland also needs libinput's command-line tools).

## Requirements

**X11** (i3, bspwm, Openbox, …):

- Xorg **21.1 or newer** (for XInput 2.4 touchpad gestures)
- a touchpad using the **libinput** driver
- **no other compositor running** (picom, compton, …), since i3-zoomer acts as one while zoomed

**Wayland** (Hyprland, GNOME, KDE Plasma):

- `libinput debug-events`: install `libinput-tools` (Debian/Ubuntu) or `libinput` (Arch, Fedora)
- your user in the **input** group, so it can read touchpad gestures: `sudo usermod -aG input $USER`, then log out and back in. This is the same requirement as libinput-gestures and fusuma. Members of the input group can read all input devices, so only do this on your own machine.
- KDE: `dbus-send` (preinstalled almost everywhere). GNOME: `gsettings` (preinstalled)

i3-zoomer picks X11 or the Wayland compositor automatically; `-b x11|hyprland|gnome|kde` overrides the choice.

## Install

### Prebuilt binary (any x86_64 Linux)

Download `i3-zoomer-x86_64-linux` from the [latest release](https://github.com/shri-acha/i3-zoomer/releases/latest). It's fully static and built by GitHub Actions from this repo.

```sh
sha256sum -c i3-zoomer-x86_64-linux.sha256
install -Dm755 i3-zoomer-x86_64-linux ~/.local/bin/i3-zoomer
```

### From source

```sh
# Debian/Ubuntu
sudo apt install build-essential libx11-dev libxrender-dev libxi-dev libxcomposite-dev libxdamage-dev libxfixes-dev libxrandr-dev
# Arch
sudo pacman -S base-devel libx11 libxrender libxi libxcomposite libxdamage libxfixes libxrandr

make
sudo make install          # or: make install PREFIX=~/.local
```

### Nix

```sh
nix-build                  # ./result/bin/i3-zoomer
nix-build static.nix       # fully static binary
```

## Usage

Start it once, for example from your i3 config:

```
exec --no-startup-id i3-zoomer
```

| Gesture / key | Action |
|---|---|
| pinch out | zoom in around the pointer (up to 16×) |
| pinch in and release | zoom out; back to normal below ~1.1× |
| `Esc` (while zoomed) | leave zoom (the key still reaches the app) |
| `pkill -USR1 i3-zoomer` | zoom in by 1.5× |
| `pkill -USR2 i3-zoomer` | zoom out by 1.5× |
| `pkill -HUP i3-zoomer` | reset to 1× (handy for an Escape-like key on Wayland) |

Optional keyboard bindings for i3:

```
bindsym $mod+equal exec --no-startup-id pkill -USR1 i3-zoomer
bindsym $mod+minus exec --no-startup-id pkill -USR2 i3-zoomer
```

Keyboard zoom steps and Escape glide smoothly; pinch follows your fingers 1:1.

Options:

| Option | Effect |
|---|---|
| `-b name` | force a backend: `x11`, `hyprland`, `gnome` or `kde` |
| `-m super` | only zoom when you pinch while holding the modifier (`super`, `alt`, `ctrl` or `shift`). Plain pinches go to apps again, e.g. browser pinch-zoom |
| `-s` | smooth (bilinear) scaling instead of sharp pixels |
| `-r fps` | cap the redraw rate (default: your monitor's refresh rate) |
| `-h`, `-v` | help, version |

The cursor stays the real hardware cursor at normal size, so it never lags. Because the zoom is centred on it, it always points at the right pixel.

## How it works

**On Wayland** no protocol lets an app magnify the screen, so i3-zoomer does the next best thing: it reads pinch gestures from `libinput debug-events` and drives the compositor's own zoom:

- **Hyprland:** sets `cursor:zoom_factor` over the IPC socket on every pinch update, so the zoom is continuous.
- **GNOME:** uses the built-in screen magnifier (`org.gnome.desktop.a11y.magnifier mag-factor`).
- **KDE Plasma:** triggers KWin's zoom-in and zoom-out shortcuts over D-Bus, which zoom in steps of 1.2×.

When it exits, it leaves the compositor unzoomed.

**On X11**

i3-zoomer takes a passive grab on touchpad pinch gestures at the root window. When a pinch starts, i3-zoomer:

1. maps the Composite overlay window with no background and an empty input shape, so the overlay starts transparent and clicks pass through it;
2. redirects all top-level windows off-screen, underneath that overlay;
3. draws every window's pixmap through an XRender scaling transform onto a back buffer, then copies it to the overlay.

Steps 1 and 2 happen inside a server grab, so the screen never flashes. When you zoom back out, i3-zoomer paints one exact 1× frame and then hands the screen back.

The view origin is `pointer × (1 − 1/zoom)`. As a result, the screen point under the cursor always shows the content that is really there, and you can reach every edge of the screen.

## Testing

- `tests/multimonitor.sh ./i3-zoomer` starts a headless Xvfb with two simulated monitors and checks pixels: only the monitor under the pointer zooms, and Escape leaves zoom. It needs Xvfb, xrandr, xdotool and ImageMagick.
- `tests/wayland.sh ./i3-zoomer` feeds recorded `libinput debug-events` output to each Wayland backend. Fake Hyprland IPC, `gsettings` and `dbus-send` record the commands i3-zoomer sends. It needs python3.

CI runs both on every push. The Wayland backends haven't been tried on a real Hyprland, GNOME or KDE session yet; reports are welcome.

## Safety

- If i3-zoomer exits or crashes, the X server drops the redirection and the normal screen comes back by itself.
- A 2-second watchdog kills i3-zoomer if its render loop ever stalls while zoomed, so a hang can't freeze your display.
- Only one instance can run at a time. i3-zoomer refuses to start if another program holds the pinch grab.
- If another compositor is running, i3-zoomer won't zoom and prints an error instead of fighting it.
- It makes no network connections and writes no files.

## Limitations

- **Other X11 compositors:** X allows only one compositor at a time, so i3-zoomer can't zoom on X11 while picom or similar is running. It prints an error instead of fighting the other compositor.
- **Sway and other wlroots compositors** (river, labwc, …) have no zoom feature for i3-zoomer to drive, and Wayland gives apps no way to magnify the screen themselves, so they aren't supported.
- **Wayland extras:** Escape and `-m` aren't available on Wayland, which hides key state from apps; bind `pkill -HUP i3-zoomer` to a key instead. KDE zooms in steps of 1.2×, and GNOME updates the zoom at most 20 times a second during a pinch.
- **App pinch gestures (X11):** with the default settings every pinch zooms the screen and apps don't see it. Use `-m super` (or another modifier) to leave plain pinches to apps.
- **Escape (X11):** Escape always leaves zoom. It still reaches the focused app as well, so pressing it in vim also exits zoom.

## License

[MIT](LICENSE)
