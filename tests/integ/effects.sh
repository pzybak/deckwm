# Effects: scanlines, glow and vignette from the theme, the effects
# toggle, the low-battery rule, and the slides for node switches and ICE
# panels (which never hold up the real windows).
. "$DECKWM_TEST_LIB"

d() { $DECKWM_MSG -f "compositor.$1" get_diag; }
shot="$DECKWM_TEST_TMP/shot.ppm"
pixel() { "$DECKWM_TESTCLIENT" --pixel "$shot" "$1" "$2"; }
red() { printf '%d' "0x$(pixel "$1" "$2" | cut -c1-2)"; }
cmd() { $DECKWM_MSG -q "$@" || fail "command failed: $*"; }
snap() { sleep 0.2; cmd screenshot "$shot"; }

TD="$DECKWM_TEST_TMP/themes"
mkdir -p "$TD"
export DECKWM_THEME_DIR="$TD"
# theme NAME LINES...: a flat theme, so effects are the only variation.
theme() {
    n=$1
    shift
    { printf 'name %s\ncolor background #808080\ncolor bar.background #808080\n' "$n"
      printf 'effect scanlines 0\neffect glow 0\neffect vignette 0\n'
      printf '%s\n' "$@"; } >"$TD/$n.theme"
}

# A laptop battery, at 80% for now.
SYS="$DECKWM_TEST_TMP/sys"
put() { mkdir -p "$(dirname "$SYS$1")"; printf '%s\n' "$2" >"$SYS$1"; }
put /sys/class/power_supply/BAT0/type Battery
put /sys/class/power_supply/BAT0/status Discharging
put /sys/class/power_supply/BAT0/capacity 80
export DECKWM_SYSROOT="$SYS"

theme scan 'effect scanlines 1'
theme vig 'effect vignette 1'
theme glow 'color background #000000' 'color bar.background #000000' \
    'color focused.border #ffffff' 'effect glow 2'
cfg="$DECKWM_TEST_TMP/cfg"
printf 'theme scan\nbar position none\neffects_battery 20\n' >"$cfg"
start_wm -c "$cfg"
expect_eq "$(d effects.enabled)" true "effects on by default"
snap
expect_eq "$(d effects.drawn)" true "post pass in use"

# Scanlines: rows darken in a repeating pattern, the darkest by 30% at
# strength 1, with the spacing from the output's scale.
P=$(d effects.scan_period)
[ "$P" -ge 2 ] || fail "scan period $P"
min=255 max=0 y=540
while [ "$y" -lt $((540 + P)) ]; do
    v=$(red 960 "$y")
    [ "$v" -lt "$min" ] && min=$v
    [ "$v" -gt "$max" ] && max=$v
    expect_eq "$(red 960 $((y + P)))" "$v" "scanline row $y repeats every $P px"
    y=$((y + 1))
done
[ "$min" -le 95 ] && [ "$min" -ge 85 ] || fail "darkest scanline row: $min (want ~90)"
[ "$max" -ge 110 ] && [ "$max" -gt $((min + 15)) ] || fail "brightest scanline row: $max"

# The toggle: off gives the flat theme color, on brings the lines back.
cmd effects toggle
snap
expect_eq "$(d effects.enabled)" false "toggled off"
expect_eq "$(d effects.drawn)" false "no post pass when off"
expect_eq "$(pixel 960 541)" 808080 "flat without effects"
cmd effects on
snap
[ "$(red 960 $((540 + P / 2)))" -lt 128 ] || fail "scanlines back after effects on"
$DECKWM_MSG -q effects sideways && fail "effects accepted a bad argument"

# Window contents keep their own pixels; deckwm's parts get the lines.
# With effects_windows yes, the lines cover the window too.
spawn_client flat --class Flat --bg 808080
sleep 0.4
set -- $(win_geom "$flat_WIN")
cx=$(($1 + $3 / 2)) cy=$(($2 + $4 / 2))
snap
expect_eq "$(d effects.masked)" true "window contents masked"
y=$cy
while [ "$y" -lt $((cy + P)) ]; do
    expect_eq "$(pixel "$cx" "$y")" 808080 "window row $y untouched by scanlines"
    y=$((y + 1))
done
printf 'theme scan\nbar position none\neffects_battery 20\neffects_windows yes\n' >"$cfg"
cmd reload
snap
expect_eq "$(d effects.windows)" true "effects_windows yes"
expect_eq "$(d effects.masked)" false "no mask with effects_windows yes"
min=255 y=$cy
while [ "$y" -lt $((cy + P)) ]; do
    v=$(red "$cx" "$y")
    [ "$v" -lt "$min" ] && min=$v
    y=$((y + 1))
done
[ "$min" -le 95 ] || fail "no scanlines over the window with effects_windows yes ($min)"
kill "$flat_PID"
wait_until sh -c "! xwininfo -id $flat_WIN >/dev/null 2>&1" || fail "flat window did not close"
printf 'theme scan\nbar position none\neffects_battery 20\n' >"$cfg"
cmd reload
sleep 0.3

# Vignette: corners darker, the center untouched.
printf 'theme vig\nbar position none\neffects_battery 20\n' >"$cfg"
cmd reload
snap
expect_eq "$(pixel 960 540)" 808080 "vignette leaves the center alone"
c=$(red 2 1077)
[ "$c" -lt 96 ] || fail "vignette corner: $c"
[ "$(red 960 1077)" -gt "$c" ] || fail "edge middle lighter than the corner"

# Glow: light spills from a bright border into the dark gap, while the
# flat inside of the window stays as it is.
printf 'theme glow\nbar position none\neffects_battery 20\n' >"$cfg"
cmd reload
spawn_client a --class A
wait_until sh -c "[ \"\$(xwininfo -tree -id $a_WIN | awk '/Parent window id:/ { print \$4 }')\" != \"\$(xwininfo -root | awk '/Window id:/ { print \$4 }')\" ]" ||
    fail "window a not framed"
sleep 0.3
f=$(frame_of "$a_WIN")
read -r fx fy fw fh <<EOF
$(win_geom "$f")
EOF
snap
[ "$fx" -ge 6 ] || fail "need a gap left of the frame (x=$fx)"
g=$(red $((fx - 3)) $((fy + fh / 2)))
[ "$g" -gt 4 ] || fail "no glow next to the border ($g)"
expect_eq "$(pixel $((fx + fw / 2)) $((fy + fh / 2)))" 000000 "flat window inside unchanged"
cmd effects off
snap
expect_eq "$(pixel $((fx - 3)) $((fy + fh / 2)))" 000000 "no glow with effects off"
cmd effects on

# Low battery: effects switch off by themselves, and come back on the
# charger. (Status is read every 2 s.)
put /sys/class/power_supply/BAT0/capacity 15
wait_until sh -c "[ \"\$($DECKWM_MSG -f compositor.effects.auto_off get_diag)\" = true ]" ||
    fail "effects stay on at 15% battery"
expect_eq "$(d effects.enabled)" false "off on low battery"
grep -q "effects off (battery low)" "$DECKWM_TEST_TMP/deckwm.log" || fail "not logged"
put /sys/class/power_supply/BAT0/status Charging
wait_until sh -c "[ \"\$($DECKWM_MSG -f compositor.effects.enabled get_diag)\" = true ]" ||
    fail "effects not back on the charger"

# Node switch, in real time: the slide runs, then ends by itself.
cmd jack right
expect_eq "$(d transition)" true "node switch slides"
win_mapped "$f" && fail "old node's windows must be gone at once"
sleep 0.5
expect_eq "$(d transition)" false "slide over"
cmd jack left
sleep 0.5
kill "$a_PID"
stop_wm

# Frozen halfway (test hook) to check where things are drawn. The new
# node comes in from the right; the old one has moved left by the eased
# amount, and its window is drawn there although it is already unmapped.
cat >"$cfg" <<EOF
theme glow
bar position none
ice t key Mod4+F9 class IceT size 50%x30% position top exec $DECKWM_TESTCLIENT --class IceT
EOF
sed -i 's/effect glow 2/effect glow 0/' "$TD/glow.theme"
export DECKWM_TEST_ANIM_HOLD=0.5
start_wm -c "$cfg"
unset DECKWM_TEST_ANIM_HOLD
spawn_client a --class A
sleep 0.3
f=$(frame_of "$a_WIN")
read -r fx fy fw fh <<EOF
$(win_geom "$f")
EOF
W=$(wa w)
cmd jack right
snap
win_mapped "$f" && fail "old window still mapped during the slide"
# fx_ease(0.5) = 0.875
off=$(awk -v w="$W" 'BEGIN { printf "%d", w * 0.875 + 0.5 }')
expect_eq "$(pixel $((fx + fw - 1 - off)) $((fy + fh / 2)))" ffffff \
    "old window's right border drawn shifted left by $off"
expect_eq "$(pixel $((fx + fw - 1)) $((fy + fh / 2)))" 000000 \
    "nothing at the old place"

# ICE panel: placed for real at once, only the picture slides; hiding
# unmaps at once too.
cmd ice t
wait_until sh -c "xwininfo -root -tree | grep -q IceT" || fail "panel did not open"
sleep 0.3
pw=$(xwininfo -root -tree | awk '/IceT/ { print $1; exit }')
[ -n "$pw" ] || fail "no panel window in: $(xwininfo -root -tree)"
pf=$(frame_of "$pw")
expect_eq "$(d sliding)" true "panel slides in"
read -r px py ppw pph <<EOF
$(win_geom "$pf")
EOF
win_mapped "$pf" || fail "panel frame mapped"
[ "$py" -ge "$(wa y)" ] || fail "panel placed at its final spot (y=$py)"
cmd ice t
win_mapped "$pf" && fail "dismissed panel must unmap at once"
kill "$a_PID"
pkill -f -- "--class IceT"
stop_wm

# animation_ms 0: no motion, effects otherwise as configured.
printf 'theme scan\nbar position none\nanimation_ms 0\n' >"$cfg"
start_wm -c "$cfg"
cmd jack right
expect_eq "$(d transition)" false "no slide with animation_ms 0"
expect_eq "$(d effects.enabled)" true "still the look"
stop_wm

# effects no in the config.
printf 'theme scan\nbar position none\neffects no\n' >"$cfg"
start_wm -c "$cfg"
expect_eq "$(d effects.enabled)" false "effects no"
snap
expect_eq "$(pixel 960 541)" 808080 "plain picture"
cmd jack right
expect_eq "$(d transition)" false "no slide with effects off"
stop_wm

# Partial redraws: a window that keeps changing (and the bar, and frame
# readings) redraw only their part, with every effect on. Afterwards the
# screen must be exactly what a whole redraw gives.
if command -v xterm >/dev/null; then
    theme all 'color focused.border #ffffff' 'color bar.text #ffffff' \
        'effect scanlines 1' 'effect glow 2' 'effect vignette 1'
    printf 'theme all\nbar seconds no\n' >"$cfg"
    start_wm -c "$cfg"
    xterm -fa Monospace -fs 10 -e sh -c \
        'i=0; while [ $i -lt 50 ]; do i=$((i + 1)); echo "line $i"; sleep 0.04; done; sleep 600' &
    sleep 1
    p0=$($DECKWM_MSG -f compositor.redraws.partial get_diag)
    sleep 1.5
    p1=$($DECKWM_MSG -f compositor.redraws.partial get_diag)
    [ "$p1" -gt "$p0" ] || fail "no partial redraws while a window changes ($p0 -> $p1)"
    sleep 1.5   # the output has stopped
    # The screen must match a whole redraw. A stats sample can land between
    # the two captures, so a difference must survive three tries.
    same() {
        for try in 1 2 3; do
            "$DECKWM_TESTCLIENT" --grab-root "$DECKWM_TEST_TMP/screen.ppm"
            cmd screenshot "$DECKWM_TEST_TMP/whole.ppm"
            cmp -s "$DECKWM_TEST_TMP/screen.ppm" "$DECKWM_TEST_TMP/whole.ppm" && return 0
            sleep 0.4
        done
        [ -n "${DECKWM_TEST_KEEP:-}" ] &&
            cp "$DECKWM_TEST_TMP/screen.ppm" "$DECKWM_TEST_TMP/whole.ppm" "$DECKWM_TEST_KEEP"
        fail "$1: the screen differs from a whole redraw"
    }
    same "partial redraws"
    # Issue #9: changes far apart stay separate areas within one frame.
    # Two windows get a new square at the same moment, again and again; an
    # area left out would keep an old gray on screen.
    spawn_client pa --class PairA --bg 404040
    spawn_client pb --class PairB --bg 404040
    sleep 0.8
    m0=$($DECKWM_MSG -f compositor.redraws.partial_multi get_diag)
    "$DECKWM_TESTCLIENT" --paint-pair "$pa_WIN" "$pb_WIN" 20 || fail "paint-pair failed"
    sleep 0.3
    # The screen as partial frames left it (same() below heals the screen
    # with its first whole redraw, so look before it). The last gray is
    # 0x20 + 19 * 37 % 0xc0 = 0x9f; window contents have no effects.
    "$DECKWM_TESTCLIENT" --grab-root "$shot"
    set -- $(win_geom "$pa_WIN") $(win_geom "$pb_WIN")
    expect_eq "$(pixel $(($1 + 30)) $(($2 + 30)))" 9f9f9f "first window's square"
    expect_eq "$(pixel $(($5 + 30)) $(($6 + 30)))" 9f9f9f "second window's square"
    m1=$($DECKWM_MSG -f compositor.redraws.partial_multi get_diag)
    [ "$m1" -gt "$m0" ] || fail "far-apart changes not drawn as separate areas ($m0 -> $m1)"
    same "separate areas"
    kill "$pa_PID" "$pb_PID"
    sleep 0.3
    # Issue #1: the console (and map) over a changing window stay drawn
    # through partial redraws.
    for ov in console map; do
        xterm -fa Monospace -fs 10 -e sh -c \
            'i=0; while [ $i -lt 40 ]; do i=$((i + 1)); echo "more $i"; sleep 0.04; done; sleep 600' &
        sleep 0.5
        cmd "$ov"
        p0=$($DECKWM_MSG -f compositor.redraws.partial get_diag)
        sleep 2.5
        p1=$($DECKWM_MSG -f compositor.redraws.partial get_diag)
        [ "$p1" -gt "$p0" ] || fail "no partial redraws under the $ov"
        same "$ov open over a changing window"
        xdotool key Escape
        sleep 0.3
    done
    pkill -x xterm
    stop_wm
fi
