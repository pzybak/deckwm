#!/bin/sh
# Screenshots of each theme on a simulated T490 panel (1920x1080, 14").
# Run through tools/make-shots.sh, which gives this a private X server.
. "$DECKWM_TEST_LIB"
OUT=${SHOTS_OUT:-/tmp/deckwm-shots}
mkdir -p "$OUT"
# The T490's panel: 1920x1080 on 309 x 174 mm (157 dpi).
"$DECKWM_TESTCLIENT" --send monitor-add eDP-1 1920x1080+0+0 309x174

# A laptop's worth of status: battery, Wi-Fi, a VPN.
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
put /proc/stat "cpu 100 0 100 800 0 0 0 0"
put /proc/meminfo "MemTotal: 16000000 kB"
export DECKWM_SYSROOT="$SYS"

shoot() {
    name=$1 theme=$2 extra=$3
    case $theme in
        phosphor-green) fg='#33ff66' bg='#010803' ;;
        phosphor-amber) fg='#ffb000' bg='#0a0600' ;;
        sprawl-noir) fg='#b9eaff' bg='#070b11' ;;
    esac
    printf 'theme %s\n%s\n' "$theme" "$extra" >"$DECKWM_TEST_TMP/cfg"
    start_wm -c "$DECKWM_TEST_TMP/cfg"
    $DECKWM_MSG -q name comms
    # Two tray icons, like nm-applet and a chat app.
    "$DECKWM_TESTCLIENT" --tray-icon NetApplet 4080ff >/dev/null &
    "$DECKWM_TESTCLIENT" --tray-icon ChatApp ffcc40 >/dev/null &
    xt() { xterm -bg "$bg" -fg "$fg" -fa Monospace -fs 10 -b 6 "$@" >/dev/null 2>&1 & }
    xt -T "~/src/deckwm" -e sh -c 'cd /usr/share && ls -la | head -40; sleep 600'
    sleep 0.6
    $DECKWM_MSG -q split v
    xt -T "build log" -e sh -c 'for i in $(seq 1 30); do echo "cc -O2 -Wall -c src/file$i.c -o build/file$i.o"; done; sleep 600'
    sleep 0.6
    $DECKWM_MSG -q focus up
    xt -T "runaway" -e sh -c 'while :; do :; done'
    sleep 0.8
    # Another node with a window, so the minimap shows it.
    $DECKWM_MSG -q jack right
    xt -T "mail"
    sleep 0.6
    $DECKWM_MSG -q jack left
    # Traffic for the Wi-Fi field.
    put /sys/class/net/wlan0/statistics/rx_bytes 700000
    put /sys/class/net/wlan0/statistics/tx_bytes 25000
    sleep 5
    $DECKWM_MSG -q focus left
    sleep 0.5
    $DECKWM_MSG -q screenshot "$OUT/$name.ppm"
    pkill -f "xterm -bg" 2>/dev/null
    pkill -f "tray-icon" 2>/dev/null
    stop_wm
    sleep 0.3
}

shoot phosphor-green phosphor-green ""
shoot phosphor-amber phosphor-amber ""
shoot sprawl-noir sprawl-noir ""
shoot sprawl-noir-sidebar sprawl-noir "bar position left"
echo "screenshots in $OUT"
