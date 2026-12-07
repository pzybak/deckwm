#!/bin/sh
# Laptop-key readout screenshots on a simulated T490 panel, in both
# themes. Volume uses this machine's sound server (WSLg's here) and is
# put back afterwards. Run through tools/make-shots.sh osd.
. "$DECKWM_TEST_LIB"
OUT=${SHOTS_OUT:-/tmp/deckwm-shots}
mkdir -p "$OUT"
"$DECKWM_TESTCLIENT" --send monitor-add eDP-1 1920x1080+0+0 309x174
SYS="$DECKWM_TEST_TMP/sys"
BL="$SYS/sys/class/backlight/intel_backlight"
mkdir -p "$BL" "$SYS/dev"
printf 'firmware\n' >"$BL/type"
printf '1000\n' >"$BL/max_brightness"
printf '450\n' >"$BL/brightness"
put() { mkdir -p "$(dirname "$SYS$1")"; printf '%s\n' "$2" >"$SYS$1"; }
put /sys/class/power_supply/BAT0/type Battery
put /sys/class/power_supply/BAT0/status Discharging
put /sys/class/power_supply/BAT0/energy_now 37000000
put /sys/class/power_supply/BAT0/energy_full 50000000
put /sys/class/power_supply/BAT0/power_now 11560000
mkfifo "$SYS/dev/rfkill"
export DECKWM_SYSROOT="$SYS"
BIN="$DECKWM_TEST_TMP/bin"
mkdir -p "$BIN"
printf '#!/bin/sh\n' >"$BIN/brightnessctl"
printf '#!/bin/sh\n' >"$BIN/xrandr"
chmod +x "$BIN"/*
export PATH="$BIN:$PATH"
printf 'eDP-1,HDMI-1\n' >"$DECKWM_TEST_TMP/outputs"
export DECKWM_TEST_OUTPUTS="$DECKWM_TEST_TMP/outputs"
exec 7<>"$SYS/dev/rfkill"
printf '\000\000\000\000\001\000\000\000' >&7
msg() { $DECKWM_MSG -q "$@"; }
pct() { $DECKWM_MSG -f volume.percent get_status; }
to() { # step the volume to $1
    while [ "$(pct)" -lt "$1" ]; do msg volume up 5; sleep 0.05; done
    while [ "$(pct)" -gt "$1" ]; do msg volume down 5; sleep 0.05; done
}

shoot() {
    theme=$1
    case $theme in
        phosphor-green) fg='#33ff66' bg='#010803' ;;
        sprawl-noir) fg='#b9eaff' bg='#070b11' ;;
    esac
    printf 'theme %s\nosd timeout 10000\n' "$theme" >"$DECKWM_TEST_TMP/cfg"
    start_wm -c "$DECKWM_TEST_TMP/cfg"
    xterm -bg "$bg" -fg "$fg" -fa Monospace -fs 10 -b 6 -T "~/src/deckwm" \
        -e sh -c 'cd /usr/share && ls -la | head -60; sleep 600' >/dev/null 2>&1 &
    sleep 1.5
    before=$(pct)
    to 70
    msg osd volume
    sleep 0.3
    msg screenshot "$OUT/osd-$theme-volume.ppm"
    to 125
    sleep 0.3
    msg screenshot "$OUT/osd-$theme-boost.ppm"
    msg volume mute
    sleep 0.3
    msg screenshot "$OUT/osd-$theme-muted.ppm"
    msg volume mute
    to "$before"
    msg osd brightness
    sleep 0.3
    msg screenshot "$OUT/osd-$theme-brightness.ppm"
    printf '\000\000\000\000\001\002\001\000' >&7
    sleep 0.3
    msg screenshot "$OUT/osd-$theme-wifi.ppm"
    printf '\000\000\000\000\001\002\000\000' >&7
    msg display
    sleep 0.4
    msg screenshot "$OUT/osd-$theme-display.ppm"
    xdotool key Escape
    pkill -f "xterm -bg" 2>/dev/null
    stop_wm
    sleep 0.3
}

shoot phosphor-green
shoot sprawl-noir
exec 7>&-
echo "screenshots in $OUT"
