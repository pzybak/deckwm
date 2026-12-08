# The bar: reserves space on its side, can differ per output, draws its
# fields, and hosts the system tray with icons recolored to the theme.
. "$DECKWM_TEST_LIB"

o() { $DECKWM_MSG -f "$1" get_outputs; }
shot="$DECKWM_TEST_TMP/shot.ppm"
pixel() { "$DECKWM_TESTCLIENT" --pixel "$shot" "$1" "$2"; }
cmd() { $DECKWM_MSG -q "$@" || fail "command failed: $*"; }
mon() { "$DECKWM_TESTCLIENT" --send "$@" || fail "monitor change failed: $*"; }

cat >"$DECKWM_TEST_TMP/cfg" <<EOF
bar position top
output R bar left
tray KeepColors original
# Exact colors below; effects are tested in effects.sh.
effects no
EOF
mon monitor-add L 1920x1080+0+0 309x174
mon monitor-add R 960x1080+1920+0 254x286
start_wm -c "$DECKWM_TEST_TMP/cfg"
wait_until sh -c "[ \"\$($DECKWM_MSG -n outputs get_outputs)\" = 2 ]" || fail "two outputs"

# L: top bar, windows start below it.
expect_eq "$(o outputs.0.bar)" top "L bar side"
bh=$(o outputs.0.bar_rect.h)
[ "$bh" -gt 20 ] && [ "$bh" -lt 80 ] || fail "bar height $bh"
expect_eq "$(o outputs.0.workarea.y)" "$bh" "work area below the bar"
# R: a stacked bar on the left edge of that monitor.
expect_eq "$(o outputs.1.bar)" left "R bar side"
bw=$(o outputs.1.bar_rect.w)
expect_eq "$(o outputs.1.workarea.x)" "$((1920 + bw))" "work area right of the side bar"
expect_eq "$(o outputs.1.bar_rect.h)" 1080 "side bar runs the full height"

# Tray: an icon docks, sits inside the bar on the laptop output, and is
# recolored; an icon from a "tray CLASS original" app keeps its colors.
"$DECKWM_TESTCLIENT" --tray-icon RedApp ff0000 >"$DECKWM_TEST_TMP/i1" &
i1_pid=$!
"$DECKWM_TESTCLIENT" --tray-icon KeepColors ff0000 >"$DECKWM_TEST_TMP/i2" &
i2_pid=$!
sleep 0.5
i1=$(cat "$DECKWM_TEST_TMP/i1")
i2=$(cat "$DECKWM_TEST_TMP/i2")
[ -n "$i1" ] && [ -n "$i2" ] || fail "tray icons did not start"
w1=$(frame_of "$i1")
read -r x1 y1 s1 s1h <<EOF
$(win_geom "$w1")
EOF
[ "$y1" -ge 0 ] && [ $((y1 + s1h)) -le "$bh" ] || fail "icon not inside the bar ($y1+$s1h)"
[ "$x1" -gt 1500 ] && [ "$x1" -lt 1920 ] || fail "icon not at the right end of L ($x1)"
expect_eq "$($DECKWM_MSG -n clients get_tree)" 0 "tray icons are not managed as windows"

cmd screenshot "$shot"
c1=$(pixel $((x1 + s1 / 2)) $((y1 + s1h / 2)))
read -r x2 y2 s2 s2h <<EOF
$(win_geom "$(frame_of "$i2")")
EOF
c2=$(pixel $((x2 + s2 / 2)) $((y2 + s2h / 2)))
expect_eq "$c2" ff0000 "original-color icon"
[ "$c1" != ff0000 ] || fail "icon was not recolored"
# Recolored red sits between the theme's dark and bright greens.
case "$c1" in
    [0-3]?[4-9a-f]?[0-6]?) ;;
    *) fail "recolored icon is not green: $c1" ;;
esac

# The bar itself is drawn: theme background and the bright rule under it.
expect_eq "$(pixel 900 $((bh - 1)))" 33ff66 "rule along the bar's inner edge"

# Closing an icon's app removes it from the tray.
kill "$i1_pid"
sleep 0.3
xwininfo -id "$w1" >/dev/null 2>&1 && fail "wrapper left behind"

# Moving R's bar on reload.
sed -i 's/output R bar left/output R bar bottom/' "$DECKWM_TEST_TMP/cfg"
cmd reload
expect_eq "$(o outputs.1.bar)" bottom "bar side changes on reload"
expect_eq "$(o outputs.1.workarea.x)" 1920 "side bar space given back"

kill "$i2_pid"
stop_wm

# Issue #2: the bar is repainted only when what it shows changes. With
# `bar seconds no` and readings that hold still, nothing asks for one.
asks() { $DECKWM_MSG get_diag | grep -o "\"$1\":[0-9]*" | cut -d: -f2; }
SYS="$DECKWM_TEST_TMP/sys"
put() { mkdir -p "$(dirname "$SYS$1")"; printf '%s\n' "$2" >"$SYS$1"; }
put /sys/class/power_supply/BAT0/type Battery
put /sys/class/power_supply/BAT0/status Discharging
put /sys/class/power_supply/BAT0/energy_now 37000000
put /sys/class/power_supply/BAT0/energy_full 50000000
put /proc/stat "cpu 1 1 1 1"
put /proc/meminfo "MemTotal: 16000000 kB"
export DECKWM_SYSROOT="$SYS"
printf 'bar position top\nbar seconds no\neffects no\n' >"$DECKWM_TEST_TMP/cfg"
start_wm -c "$DECKWM_TEST_TMP/cfg"
# Issue #3 too: an idle window's frame readings hold still, so its header
# isn't repainted either. Its readings settle after two samples.
spawn_client idle
sleep 5
# Before the fix: every second, every status sample and the frame every
# stats sample (about 8 in 4.5 s), every time. Now only a real change asks:
# a minute turning over, or the idle client's real CPU reading flickering
# to 0.1% (it's read from the real /proc, and a busy machine makes that
# happen now and then). So one quiet window out of three proves it.
quiet=no
for try in 1 2 3; do
    a0=$(asks wm.c)
    sleep 4.5
    a1=$(asks wm.c)
    if [ $((${a1:-0} - ${a0:-0})) -le 1 ]; then
        quiet=yes
        break
    fi
done
[ "$quiet" = yes ] || fail "bar or frame repainted while nothing changed ($a0 -> $a1)"
# A new reading shows by the next sample, as a partial redraw that looks
# the same as a whole one.
p0=$($DECKWM_MSG -f compositor.redraws.partial get_diag)
put /sys/class/power_supply/BAT0/energy_now 20000000
tries=0
while [ "$(asks wm.c)" = "$a1" ] && [ $tries -lt 60 ]; do sleep 0.05; tries=$((tries + 1)); done
[ "$(asks wm.c)" != "$a1" ] || fail "bar not repainted for a new battery reading"
sleep 0.2
p1=$($DECKWM_MSG -f compositor.redraws.partial get_diag)
[ "$p1" -gt "$p0" ] || fail "the new reading was not a partial redraw ($p0 -> $p1)"
expect_eq "$($DECKWM_MSG -f battery.percent get_status)" 40 "battery reading"
# A comparison that doesn't count gets a new reading (one percent down).
e=20000000
drain() {
    a=$(asks wm.c)
    e=$((e - 500000))
    put /sys/class/power_supply/BAT0/energy_now "$e"
    t=0
    while [ "$(asks wm.c)" = "$a" ] && [ $t -lt 60 ]; do sleep 0.05; t=$((t + 1)); done
}
screen_matches_redraw "bar" drain
kill "$idle_PID"
stop_wm
