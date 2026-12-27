# i3-zoomer

**Full-screen live pinch-to-zoom for X11.** Pinch out on your touchpad and the whole screen zooms around the pointer, like on macOS. Pinch in and it goes back. It works with i3 and other window managers that don't come with a compositor.

- **Live:** videos, terminals and scrolling all keep updating while you're zoomed in.
- **Precise:** the zoom tracks the pointer proportionally, so the pixel under the cursor is always the real one. Clicks land exactly where you see them.
- **Multi-monitor aware:** only the monitor under the pointer zooms, the others stay live at 1×, and the zoom follows the pointer across monitors.
- **Fast:** XRender does the scaling inside the X server, and i3-zoomer redraws only when the pointer moves, the zoom changes or a window updates.
- **Zero cost when idle:** when you're not zoomed, nothing is redirected and i3-zoomer sleeps (0% CPU).
- **One file:** a single C file of about 400 lines, with no runtime dependencies in the static build.

## Requirements

- Xorg **21.1 or newer** (for XInput 2.4 touchpad gestures)
- a touchpad using the **libinput** driver
- **no other compositor running** (picom, compton, …), since i3-zoomer acts as one while zoomed
- not Wayland: Wayland compositors handle zoom themselves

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
| `Esc` (while zoomed) | leave zoom immediately |
| `pkill -USR1 i3-zoomer` | zoom in by 1.5× |
| `pkill -USR2 i3-zoomer` | zoom out by 1.5× |

Optional keyboard bindings for i3:

```
bindsym $mod+equal exec --no-startup-id pkill -USR1 i3-zoomer
bindsym $mod+minus exec --no-startup-id pkill -USR2 i3-zoomer
```

Options: `-r fps` sets the maximum redraw rate while zoomed (default 60). `-h` shows help and `-v` shows the version.

## How it works

i3-zoomer takes a passive grab on touchpad pinch gestures at the root window. When a pinch starts, i3-zoomer:

1. maps the Composite overlay window with no background and an empty input shape, so the overlay starts transparent and clicks pass through it;
2. redirects all top-level windows off-screen, underneath that overlay;
3. draws every window's pixmap through an XRender scaling transform onto a back buffer, then copies it to the overlay.

Steps 1 and 2 happen inside a server grab, so the screen never flashes. When you zoom back out, i3-zoomer paints one exact 1× frame and then hands the screen back.

The view origin is `pointer × (1 − 1/zoom)`. As a result, the screen point under the cursor always shows the content that is really there, and you can reach every edge of the screen.

## Testing

`tests/multimonitor.sh ./i3-zoomer` starts a headless Xvfb with two simulated monitors and checks pixels to confirm that only the monitor under the pointer zooms. It needs Xvfb, xrandr, xdotool and ImageMagick. CI runs it on every push.

## Safety

- If i3-zoomer exits or crashes, the X server drops the redirection and the normal screen comes back by itself.
- A 2-second watchdog kills i3-zoomer if its render loop ever stalls while zoomed, so a hang can't freeze your display.
- Only one instance can run at a time. i3-zoomer refuses to start if another program holds the pinch grab.
- If another compositor is running, i3-zoomer won't zoom and prints an error instead of fighting it.
- It makes no network connections and writes no files.

## Limitations

- **App pinch gestures:** i3-zoomer takes every touchpad pinch, so in-app pinch-zoom (in browsers, for example) doesn't work while it runs.
- **Escape while zoomed:** Escape is taken by i3-zoomer while you're zoomed in, so it exits the zoom instead of reaching the app. When you're not zoomed, Escape works normally.
- **Cursor size:** the cursor isn't magnified, only the content.

## License

[MIT](LICENSE)
