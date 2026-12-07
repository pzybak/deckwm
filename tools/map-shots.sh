#!/bin/sh
# Grid map screenshots on a simulated T490 panel, in both themes: the
# overview, and the map window tiled next to a terminal. Run through
# tools/make-shots.sh map.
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
export DECKWM_SYSROOT="$SYS"
msg() { $DECKWM_MSG -q "$@"; }
tc() { "$DECKWM_TESTCLIENT" "$@" >/dev/null & sleep 0.4; }

shoot() {
    theme=$1
    case $theme in
        phosphor-green) fg='#33ff66' bg='#010803' ;;
        sprawl-noir) fg='#b9eaff' bg='#070b11' ;;
    esac
    xt() { xterm -bg "$bg" -fg "$fg" -fa Monospace -fs 10 -b 6 "$@" >/dev/null 2>&1 & sleep 0.6; }
    printf 'theme %s\n' "$theme" >"$DECKWM_TEST_TMP/cfg"
    start_wm -c "$DECKWM_TEST_TMP/cfg"
    # 4,3 comms: two terminals stacked.
    msg name comms
    xt -T "~/src/deckwm" -e sh -c 'cd /usr/share && ls -la | head -40; sleep 600'
    msg split v
    xt -T "build log" -e sh -c 'sleep 600'
    # 4,2 build: one terminal that wants attention.
    msg jack up
    msg name build
    msg pin 3
    tc --class XTerm --title "make: *** [all] Error 2" --urgent
    # 3,3: player and mixer side by side.
    msg jack 3,3
    tc --class mpv --title "night city.mkv"
    tc --class Pavucontrol --title "Volume Control"
    # 6,3: three tabbed.
    msg jack 6,3
    tc --class KeePassXC --title "vault.kdbx"
    tc --class Signal --title "Signal"
    tc --class Thunderbird --title "Inbox"
    msg layout tabbed
    # 5,3 mail, with a floating dialog.
    msg jack 5,3
    msg name mail
    tc --class firefox --title "deckwm issues - Mozilla Firefox"
    tc --class firefox --title "Save As" --type dialog --transient-for 0 --size 500x300
    # 5,1 vault: kept empty by its pin.
    msg pin 9 5,1
    msg name --node 5,1 vault
    msg jack 4,3
    sleep 0.5
    msg map
    xdotool key Right
    sleep 0.4
    msg screenshot "$OUT/map-$theme.ppm"
    xdotool key Escape
    sleep 0.2
    # The map window, tiled next to the terminals.
    msg focus up
    msg split h
    msg map window
    sleep 0.6
    msg screenshot "$OUT/map-window-$theme.ppm"
    pkill -f "xterm -bg" 2>/dev/null
    pkill -f deckwm-testclient 2>/dev/null
    stop_wm
    sleep 0.3
}

shoot phosphor-green
shoot sprawl-noir
echo "screenshots in $OUT"
