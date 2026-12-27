# izoom

Full-screen live zoom for X11 / i3, driven by touchpad pinch.

- **Pinch out**: the whole screen zooms around the pointer (up to 16x).
- **Pinch in** and let go: back to normal.
- Clicks land exactly where you see them (proportional pointer tracking).
- While zoomed it acts as a tiny compositor: XRender does the scaling in the X server, and it redraws only on pointer move, zoom change or window damage. When idle it uses 0% CPU.

Needs Xorg 21.1+ (XInput 2.4 gestures), a libinput touchpad, and no other compositor running.

## Build

```sh
nix-build          # -> ./result/bin/izoom
# or
cc -O2 -o izoom izoom.c -lX11 -lXrender -lXi -lXcomposite -lXdamage -lXfixes
```

## i3

```
exec --no-startup-id izoom
bindsym $mod+equal exec pkill -USR1 izoom   # zoom in
bindsym $mod+minus exec pkill -USR2 izoom   # zoom out
```
