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
