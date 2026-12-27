#!/usr/bin/env bash
# Two simulated monitors in Xvfb: only the monitor under the pointer may zoom,
# and Escape leaves zoom.
# Needs: Xvfb, xrandr, xdotool, ImageMagick (magick). Usage: tests/multimonitor.sh ./i3-zoomer
set -euo pipefail
MAGICK=$(command -v magick || command -v convert)   # ImageMagick 7 or 6
BIN=$(realpath "${1:-./i3-zoomer}")
T=$(mktemp -d); trap 'kill $ZP $XP 2>/dev/null || true; rm -rf "$T"' EXIT
export DISPLAY=:${TEST_DISPLAY:-77}
ZP=; XP=

# -noreset: otherwise Xvfb resets (dropping the monitors) whenever its last client leaves
Xvfb "$DISPLAY" -screen 0 3840x1080x24 +extension Composite -noreset -nolisten tcp >"$T/xvfb.log" 2>&1 & XP=$!
for _ in $(seq 50); do xrandr >/dev/null 2>&1 && break; sleep 0.1; done
xrandr --setmonitor LEFT  1920/500x1080/280+0+0    none
xrandr --setmonitor RIGHT 1920/500x1080/280+1920+0 none

# red window with a white circle (r=80) at screen (700,400); blue with a square (±70) at (2600,400)
"$MAGICK" -size 1900x1060 xc:'#c03030' -fill white -draw 'circle 690,390 690,470' "$T/l.png"
"$MAGICK" -size 1900x1060 xc:'#3050c0' -fill white -draw 'rectangle 600,320 740,460' "$T/r.png"
display -geometry +10+10 "$T/l.png" &
display -geometry +1930+10 "$T/r.png" &
sleep 1.5

"$BIN" >"$T/zoomer.log" 2>&1 & ZP=$!
sleep 0.5

px() { import -window root "$T/s.png"; "$MAGICK" "$T/s.png" -format "%[pixel:p{$1,$2}]" info:; }
fails=0
colour() {  # white | red | blue | other
    case "$1" in
        white|"srgb(255,255,255)") echo white ;;
        "srgb(192,48,48)") echo red ;;
        "srgb(48,80,192)") echo blue ;;
        *) echo "other:$1" ;;
    esac
}
check() {  # name x y expected-colour
    local got; got=$(colour "$(px "$2" "$3")")
    if [[ $got == "$4" || ( $4 == not-red && $got != red ) ]]; then echo "ok   $1"; else echo "FAIL $1 (pixel $2,$3 is $got, wanted $4)"; fails=$((fails+1)); fi
}
# 120px below each shape's centre: background at 1x, inside the shape at 2.25x
xdotool mousemove 700 400; sleep 0.3
check "normal: left 1x"            700 520 red
check "normal: right 1x"          2600 520 blue
kill -USR1 $ZP; sleep 0.2; kill -USR1 $ZP; sleep 0.5     # zoom 2.25x
check "left zoomed: left 2.25x"    700 520 white
check "left zoomed: right stays"  2600 520 blue
xdotool mousemove 2600 400; sleep 0.5
check "right zoomed: right 2.25x" 2600 520 white
check "right zoomed: left back"    700 520 red
kill -USR2 $ZP; sleep 0.2; kill -USR2 $ZP; sleep 0.5     # back to 1x
check "off: right 1x"             2600 520 blue
# Escape: pointer over the bare root (windows start at x=10) so the key reaches no app.
# Zoomed 2.25x around (5,5), screen x=12 shows source x~8 (root, not red); at 1x it's red.
xdotool mousemove 5 5; sleep 0.3
kill -USR1 $ZP; sleep 0.2; kill -USR1 $ZP; sleep 0.5
check "zoomed at corner"            12 30 not-red
xdotool key Escape; sleep 0.5
check "Escape: back to 1x"          12 30 red
kill -0 $ZP || { echo "FAIL i3-zoomer died"; cat "$T/zoomer.log"; exit 1; }
[[ $fails == 0 ]] && echo "all passed" || { echo "$fails failed"; exit 1; }
