#!/bin/sh
# Notification screenshots on a simulated T490 panel, in both themes:
# a stack with a critical card, actions, progress and "+1 more", and the
# bar's count after do-not-disturb. Run through tools/make-shots.sh notify.
. "$DECKWM_TEST_LIB"
OUT=${SHOTS_OUT:-/tmp/deckwm-shots}
mkdir -p "$OUT"
"$DECKWM_TESTCLIENT" --send monitor-add eDP-1 1920x1080+0+0 309x174
SYS="$DECKWM_TEST_TMP/sys"
put() { mkdir -p "$(dirname "$SYS$1")"; printf '%s\n' "$2" >"$SYS$1"; }
put /sys/class/power_supply/BAT0/type Battery
put /sys/class/power_supply/BAT0/status Discharging
put /sys/class/power_supply/BAT0/energy_now 4500000
put /sys/class/power_supply/BAT0/energy_full 50000000
put /sys/class/power_supply/BAT0/power_now 11560000
export DECKWM_SYSROOT="$SYS"
dbus-daemon --session --fork --print-address=3 --print-pid=4 \
    3>"$DECKWM_TEST_TMP/bus.addr" 4>"$DECKWM_TEST_TMP/bus.pid"
DBUS_SESSION_BUS_ADDRESS=$(cat "$DECKWM_TEST_TMP/bus.addr")
export DBUS_SESSION_BUS_ADDRESS
msg() { $DECKWM_MSG -q "$@"; }
send() { $DECKWM_NOTIFY "$@" >/dev/null; }

shoot() {
    theme=$1
    case $theme in
        phosphor-green) fg='#33ff66' bg='#010803' ;;
        sprawl-noir) fg='#b9eaff' bg='#070b11' ;;
    esac
    printf 'theme %s\n' "$theme" >"$DECKWM_TEST_TMP/cfg"
    start_wm -c "$DECKWM_TEST_TMP/cfg"
    wait_for_log "notifications: serving"
    xterm -bg "$bg" -fg "$fg" -fa Monospace -fs 10 -b 6 -T "~/src/deckwm" \
        -e sh -c 'cd /usr/share && ls -la | head -60; sleep 600' >/dev/null 2>&1 &
    sleep 1.2
    send --app thunderbird --summary "3 new messages" --timeout 0
    send --app firefox --summary "Downloading ice-breaker.tar.gz" --progress 66 --timeout 0
    send --app signal --summary Molly --timeout 0 --action default:Open \
        --action reply:Reply --action read:"Mark read" \
        --body "razor girl says the job's on. meet at the <b>Chatsubo</b>, 0300. bring the deck, and the ice breaker. don't be late."
    send --app upower --summary "Battery low: 9%" --urgency 2 \
        --body "About 18 minutes left. Plug in the charger."
    sleep 0.6
    msg screenshot "$OUT/notify-$theme.ppm"
    msg notify dismiss-all
    msg notify dnd on
    send --app signal --summary "missed 1"
    send --app signal --summary "missed 2"
    sleep 0.3
    msg screenshot "$OUT/notify-$theme-dnd.ppm"
    msg notify dnd off
    pkill -f "xterm -bg" 2>/dev/null
    stop_wm
    sleep 0.3
}

shoot phosphor-green
shoot sprawl-noir
kill "$(cat "$DECKWM_TEST_TMP/bus.pid")"
echo "screenshots in $OUT"
