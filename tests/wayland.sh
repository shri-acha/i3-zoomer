#!/usr/bin/env bash
# Wayland backends without a Wayland session: recorded `libinput debug-events` output is
# fed in, and fake Hyprland IPC / gsettings / dbus-send record what i3-zoomer asks for.
# Needs python3. Usage: tests/wayland.sh ./i3-zoomer
set -euo pipefail
BIN=$(realpath "${1:-./i3-zoomer}")
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
fails=0
ok()   { echo "ok   $1"; }
fail() { echo "FAIL $1"; fails=$((fails+1)); }

# Two pinches in libinput 1.2x format: out to 2x, then back in to 1x. Includes the
# device-added line, a repeat-count column ("  2 ") and a cancelled end, as libinput prints.
TAB=$'\t'
cat > "$T/events" <<EOT
-event7   DEVICE_ADDED            SYNA7DB5:00 06CB:CD41 Touchpad    seat0 default group7  cap:pg  size 102x66mm tap(dl off) left scroll-nat scroll-2fg-edge click-buttonareas-clickfinger dwt-on dwtp-on
-event7   GESTURE_PINCH_BEGIN     +1.000s${TAB}2
 event7   GESTURE_PINCH_UPDATE    +1.010s${TAB}2  0.10/ 0.00 ( 0.20/ 0.00 unaccelerated)  1.20 @  0.00
 event7   GESTURE_PINCH_UPDATE      2 +1.020s${TAB}2  0.10/ 0.00 ( 0.20/ 0.00 unaccelerated)  1.60 @  0.10
 event7   GESTURE_PINCH_UPDATE      3 +1.030s${TAB}2 -0.10/ 0.00 (-0.20/ 0.00 unaccelerated)  2.00 @ -0.10
 event7   GESTURE_PINCH_END       +1.040s${TAB}2
-event7   GESTURE_PINCH_BEGIN     +2.000s${TAB}2
 event7   GESTURE_PINCH_UPDATE    +2.010s${TAB}2  0.00/ 0.00 ( 0.00/ 0.00 unaccelerated)  0.80 @  0.00
 event7   GESTURE_PINCH_UPDATE      2 +2.020s${TAB}2  0.00/ 0.00 ( 0.00/ 0.00 unaccelerated)  0.52 @  0.00
 event7   GESTURE_PINCH_END       +2.030s${TAB}2 cancelled
EOT
# Feed the first pinch, pause so it's applied on its own, then the second.
export I3_ZOOMER_LIBINPUT_CMD="head -6 '$T/events'; sleep 0.3; tail -n +7 '$T/events'; sleep 0.3"
export WAYLAND_DISPLAY=wayland-test XDG_RUNTIME_DIR="$T"
unset HYPRLAND_INSTANCE_SIGNATURE XDG_CURRENT_DESKTOP DISPLAY || true

# ---- Hyprland: fake IPC socket that logs commands and answers "ok"
mkdir -p "$T/hypr/TESTSIG"
python3 - "$T/hypr/TESTSIG/.socket.sock" "$T/hypr.log" <<'PY' &
import socket, sys, os
path, log = sys.argv[1], sys.argv[2]
s = socket.socket(socket.AF_UNIX); s.bind(path); s.listen(8); s.settimeout(5)
with open(log, "w") as f:
    try:
        while True:
            c, _ = s.accept(); f.write(c.recv(4096).decode() + "\n"); f.flush(); c.sendall(b"ok"); c.close()
    except socket.timeout:
        pass
PY
PY_PID=$!
for _ in $(seq 50); do [[ -S "$T/hypr/TESTSIG/.socket.sock" ]] && break; sleep 0.1; done
HYPRLAND_INSTANCE_SIGNATURE=TESTSIG "$BIN" >"$T/out" 2>&1 || true
kill $PY_PID 2>/dev/null || true; wait $PY_PID 2>/dev/null || true
cat "$T/hypr.log" | sed 's/^/     hyprland: /'
grep -qx 'keyword cursor:zoom_factor 2.000' "$T/hypr.log" && ok "hyprland: pinch out sets 2x" || fail "hyprland: pinch out sets 2x"
[[ $(tail -1 "$T/hypr.log") == 'keyword cursor:zoom_factor 1.000' ]] && ok "hyprland: pinch in resets to 1x" || fail "hyprland: pinch in resets to 1x"
grep -q 'libinput debug-events. stopped' "$T/out" && ok "hyprland: clear message when libinput stops" || fail "hyprland: libinput stop message"

# ---- GNOME and KDE: fake gsettings / dbus-send on PATH
mkdir -p "$T/bin"
printf '#!/bin/sh\necho "gsettings $*" >> "%s/calls"\n' "$T" > "$T/bin/gsettings"
printf '#!/bin/sh\necho "dbus-send $*" >> "%s/calls"\n' "$T" > "$T/bin/dbus-send"
chmod +x "$T/bin/"*

: > "$T/calls"
PATH="$T/bin:$PATH" XDG_CURRENT_DESKTOP=GNOME "$BIN" >"$T/out" 2>&1 || true
sed 's/^/     gnome: /' "$T/calls"
grep -q 'screen-magnifier-enabled true' "$T/calls" && ok "gnome: magnifier enabled" || fail "gnome: magnifier enabled"
grep -q 'mag-factor 2.00' "$T/calls" && ok "gnome: mag-factor 2.00" || fail "gnome: mag-factor 2.00"
[[ $(tail -1 "$T/calls") == *'screen-magnifier-enabled false' ]] && ok "gnome: magnifier disabled at 1x" || fail "gnome: magnifier disabled at 1x"

: > "$T/calls"
PATH="$T/bin:$PATH" XDG_CURRENT_DESKTOP=KDE "$BIN" >"$T/out" 2>&1 || true
ins=$(grep -c 'string:view_zoom_in' "$T/calls" || true)
echo "     kde: $ins x view_zoom_in, then $(tail -1 "$T/calls" | grep -o 'string:.*')"
[[ $ins == 4 ]] && ok "kde: 2x = 4 zoom-in steps of 1.2" || fail "kde: expected 4 zoom-in steps, got $ins"
[[ $(tail -1 "$T/calls") == *'string:view_actual_size' ]] && ok "kde: back to actual size" || fail "kde: back to actual size"

# ---- unsupported compositor (e.g. Sway) is refused with an explanation
if XDG_CURRENT_DESKTOP=sway "$BIN" >"$T/out" 2>&1; then fail "sway refused"; else
    grep -q "isn't supported" "$T/out" && ok "sway: refused with explanation" || fail "sway: message"; fi

[[ $fails == 0 ]] && echo "all passed" || { echo "$fails failed"; exit 1; }
