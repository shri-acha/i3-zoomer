# izoom

Full-screen live zoom for X11 / i3, driven by touchpad pinch.

- **Pinch out**: the whole screen zooms around the pointer (up to 16x).
- **Pinch in** and let go: back to normal.
- Clicks land exactly where you see them (proportional pointer tracking).
- While zoomed it acts as a tiny compositor: XRender does the scaling in the X server, and it redraws only on pointer move, zoom change or window damage. When idle it uses 0% CPU.

Needs Xorg 21.1+ (XInput 2.4 gestures), a libinput touchpad, and no other compositor running.

## Install

Download `izoom-x86_64-linux` from the [latest release](https://github.com/shri-acha/i3-zoomer/releases/latest). It's a fully static
binary, so it runs on any x86_64 Linux with an X server, no libraries needed:

```sh
chmod +x izoom-x86_64-linux && mv izoom-x86_64-linux ~/.local/bin/izoom
```

## Safety

- If izoom exits or crashes, the X server drops its redirection and restores the normal screen.
- A 2-second watchdog kills izoom if its render loop ever stalls while zoomed, so a hang can't freeze your screen.
- Only one instance can run at a time, and it refuses to start if another program holds the pinch grab.
- It won't zoom while another compositor is running. Instead of fighting that compositor, it prints an error.
- It makes no network connections and writes no files.

## Build


```sh
nix-build              # -> ./result/bin/izoom
nix-build static.nix   # -> fully static release binary
# or
cc -O2 -o izoom izoom.c -lX11 -lXrender -lXi -lXcomposite -lXdamage -lXfixes
```

## i3

```
exec --no-startup-id izoom
bindsym $mod+equal exec pkill -USR1 izoom   # zoom in
bindsym $mod+minus exec pkill -USR2 izoom   # zoom out
```
