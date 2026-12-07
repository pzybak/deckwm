#!/bin/sh
# Effect screenshots on a simulated T490 panel: each theme with effects
# off, at the theme's strength and at double, plus node-switch and ICE
# slides frozen part way. Also measures frame times. Run through
# tools/make-shots.sh fx, which gives this a private X server.
. "$DECKWM_TEST_LIB"
OUT=${SHOTS_OUT:-/tmp/deckwm-shots}
mkdir -p "$OUT"
"$DECKWM_TESTCLIENT" --send monitor-add eDP-1 1920x1080+0+0 309x174

SYS="$DECKWM_TEST_TMP/sys"
put() { mkdir -p "$(dirname "$SYS$1")"; printf '%s\n' "$2" >"$SYS$1"; }
put /sys/class/power_supply/BAT0/type Battery
put /sys/class/power_supply/BAT0/status Discharging
put /sys/class/power_supply/BAT0/energy_now 37000000
put /sys/class/power_supply/BAT0/energy_full 50000000
put /sys/class/power_supply/BAT0/power_now 11560000
put /sys/class/net/wlan0/operstate up
put /sys/class/net/wlan0/wireless/x ""
put /sys/class/net/wlan0/statistics/rx_bytes 1000
put /sys/class/net/wlan0/statistics/tx_bytes 1000
put /proc/net/wireless "wlan0: 0000   49.  -61.  -256 0 0 0 0 0 0"
export DECKWM_SYSROOT="$SYS"
TD="$DECKWM_TEST_TMP/themes"
mkdir -p "$TD"
export DECKWM_THEME_DIR="$TD"
export DECKWM_FRAME_TIMING=1
msg() { $DECKWM_MSG -q "$@"; }
diag() { $DECKWM_MSG -f "compositor.$1" get_diag; }

# fxtheme BASE FACTOR: the theme as "fx" with effect strengths scaled.
fxtheme() {
    awk -v f="$2" '
        /^name / { print "name fx"; next }
        /^effect / { printf "effect %s %.2f\n", $2, $3 * f; next }
        { print }' "data/themes/$1.theme" >"$TD/fx.theme"
}

# Average frame time over 40 redraws, in ms (GPU work included).
frame_ms() {
    f0=$(diag frames)
    a0=$(diag avg_ms)
    i=0
    while [ $i -lt 20 ]; do
        msg focus up
        sleep 0.03
        msg focus down
        sleep 0.03
        i=$((i + 1))
    done
    f1=$(diag frames)
    a1=$(diag avg_ms)
    awk -v f0="$f0" -v a0="$a0" -v f1="$f1" -v a1="$a1" \
        'BEGIN { if (f1 > f0) printf "%.2f", (a1 * f1 - a0 * f0) / (f1 - f0); else print "?" }'
}

scene() {
    fg=$1 bg=$2
    msg name comms
    "$DECKWM_TESTCLIENT" --tray-icon NetApplet 4080ff >/dev/null &
    xt() { xterm -bg "$bg" -fg "$fg" -fa Monospace -fs 10 -b 6 "$@" >/dev/null 2>&1 & }
    xt -T "~/src/deckwm" -e sh -c 'cd /usr/share && ls -la | head -40; sleep 600'
    sleep 0.6
    msg split v
    xt -T "build log" -e sh -c 'for i in $(seq 1 30); do echo "cc -O2 -Wall -c src/file$i.c -o build/file$i.o"; done; sleep 600'
    sleep 0.6
    msg focus up
    sleep 0.3
    [ "${3:-}" = one-node ] && return
    msg jack right
    xt -T "mail" -e sh -c 'printf "From: Armitage\nSubject: the job\n\nCase. Straylight Run, 0300.\n"; sleep 600'
    sleep 0.6
    msg jack left
    sleep 0.6
}

TIMES="$OUT/frame-times.txt"
: >"$TIMES"
for t in phosphor-green sprawl-noir; do
    case $t in
        phosphor-green) fg='#33ff66' bg='#010803' ;;
        sprawl-noir) fg='#b9eaff' bg='#070b11' ;;
    esac
    fxtheme "$t" 1
    printf 'theme fx\n' >"$DECKWM_TEST_TMP/cfg"
    start_wm -c "$DECKWM_TEST_TMP/cfg"
    scene "$fg" "$bg"
    msg effects off
    sleep 0.3
    msg screenshot "$OUT/$t-fx-off.ppm"
    off=$(frame_ms)
    msg effects on
    sleep 0.3
    msg screenshot "$OUT/$t-fx-1x.ppm"
    on=$(frame_ms)
    # The same with the effects over window contents too.
    printf 'theme fx\neffects_windows yes\n' >"$DECKWM_TEST_TMP/cfg"
    msg reload
    sleep 0.5
    msg screenshot "$OUT/$t-fx-1x-windows.ppm"
    onw=$(frame_ms)
    printf 'theme fx\n' >"$DECKWM_TEST_TMP/cfg"
    fxtheme "$t" 2
    msg reload
    sleep 0.5
    msg screenshot "$OUT/$t-fx-2x.ppm"
    on2=$(frame_ms)
    printf '%s: effects off %s ms, theme strength %s ms (over windows too: %s ms), double %s ms\n' \
        "$t" "$off" "$on" "$onw" "$on2" >>"$TIMES"
    pkill -f "xterm -bg" 2>/dev/null
    pkill -f "tray-icon" 2>/dev/null
    stop_wm
    sleep 0.3
done

# Slides, frozen at 35% of their time (73% of the way, after easing).
fxtheme phosphor-green 1
cat >"$DECKWM_TEST_TMP/ice-term" <<'EOF'
#!/bin/sh
exec xterm -T ice -bg '#010803' -fg '#33ff66' -fa Monospace -fs 10 -b 6 \
    -e sh -c 'for i in 1 2 3 4 5 6 7 8 9 10 11 12; do echo "ICE line $i: summoned terminal"; done; sleep 600'
EOF
chmod +x "$DECKWM_TEST_TMP/ice-term"
cat >"$DECKWM_TEST_TMP/cfg" <<EOF
theme fx
ice term key Mod4+grave size 100%x45% position top exec $DECKWM_TEST_TMP/ice-term
EOF
export DECKWM_TEST_ANIM_HOLD=0.35
start_wm -c "$DECKWM_TEST_TMP/cfg"
scene '#33ff66' '#010803'
msg jack right
sleep 0.4
msg screenshot "$OUT/slide-node.ppm"
pkill -f "xterm -bg" 2>/dev/null
pkill -f "tray-icon" 2>/dev/null
stop_wm
sleep 0.3
start_wm -c "$DECKWM_TEST_TMP/cfg"
scene '#33ff66' '#010803' one-node
msg ice term
sleep 1.2
msg screenshot "$OUT/slide-ice.ppm"
pkill -f "xterm" 2>/dev/null
pkill -f "tray-icon" 2>/dev/null
stop_wm
unset DECKWM_TEST_ANIM_HOLD
cat "$TIMES"
echo "screenshots in $OUT"
