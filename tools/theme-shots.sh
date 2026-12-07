#!/bin/sh
# Screenshots of each theme on a simulated T490 panel (1920x1080, 14").
#   tools/theme-shots.sh BUILD_DIR OUT_DIR
# Run through tests/integ/run.sh so it gets a private X server:
#   DECKWM_TESTCLIENT=... DECKWM_MSG=... sh tests/integ/run.sh build/deckwm tools/theme-shots.sh
. "$DECKWM_TEST_LIB"
OUT=${SHOTS_OUT:-/tmp/deckwm-shots}
mkdir -p "$OUT"
# The T490's panel: 1920x1080 on 309 x 174 mm (157 dpi).
"$DECKWM_TESTCLIENT" --send monitor-add eDP-1 1920x1080+0+0 309x174

for theme in phosphor-green phosphor-amber sprawl-noir; do
    case $theme in
        phosphor-green) fg='#33ff66' bg='#010803' ;;
        phosphor-amber) fg='#ffb000' bg='#0a0600' ;;
        sprawl-noir) fg='#b9eaff' bg='#070b11' ;;
    esac
    printf 'theme %s\n' "$theme" >"$DECKWM_TEST_TMP/cfg"
    start_wm -c "$DECKWM_TEST_TMP/cfg"
    xt() { xterm -bg "$bg" -fg "$fg" -fa Monospace -fs 10 -b 6 "$@" >/dev/null 2>&1 & }
    xt -T "~/src/deckwm" -e sh -c 'cd /usr/share && ls -la | head -40; sleep 600'
    sleep 0.6
    $DECKWM_MSG -q split v
    xt -T "build log" -e sh -c 'for i in $(seq 1 30); do echo "cc -O2 -Wall -c src/file$i.c -o build/file$i.o"; done; sleep 600'
    sleep 0.6
    $DECKWM_MSG -q focus up
    # A busy process: its CPU field crosses the alert threshold.
    xt -T "runaway" -e sh -c 'while :; do :; done'
    sleep 5   # two stats samples
    $DECKWM_MSG -q focus left
    sleep 0.5
    $DECKWM_MSG -q screenshot "$OUT/$theme.ppm"
    pkill -f "xterm -bg" 2>/dev/null
    stop_wm
    sleep 0.3
done
echo "screenshots in $OUT"
