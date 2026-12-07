#!/bin/sh
# Boot panel screenshots on a simulated T490 panel, in both themes: the
# first login after a boot with a profile still starting (one slot
# waiting), :diag, a login with a config mistake, and the :snapshot
# readout. Run through tools/make-shots.sh boot.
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
put /proc/net/wireless "wlan0: 0000   49.  -61.  -256 0 0 0 0 0 0"
put /proc/sys/kernel/random/boot_id 3f1c2a9e-5b7d-4c11-9e0a-77d2b8c4e6f1
export DECKWM_SYSROOT="$SYS"
export USER=case
# A home of its own, so paths read like the laptop's.
export HOME="$DECKWM_TEST_TMP/home"
export XDG_CONFIG_HOME="$HOME/.config"
mkdir -p "$XDG_CONFIG_HOME/deckwm"
CFG="$XDG_CONFIG_HOME/deckwm/config"

# Session and system buses, with a stand-in logind, as on the laptop.
for b in ses sys; do
    dbus-daemon --session --fork --print-address=3 --print-pid=4 \
        3>"$DECKWM_TEST_TMP/$b.addr" 4>"$DECKWM_TEST_TMP/$b.pid"
done
export DBUS_SESSION_BUS_ADDRESS="$(cat "$DECKWM_TEST_TMP/ses.addr")"
export DBUS_SYSTEM_BUS_ADDRESS="$(cat "$DECKWM_TEST_TMP/sys.addr")"
mkfifo "$DECKWM_TEST_TMP/logind.in"
"$DECKWM_FAKE_LOGIND" <"$DECKWM_TEST_TMP/logind.in" >/dev/null &
LOGIND=$!
exec 8>"$DECKWM_TEST_TMP/logind.in"

msg() { $DECKWM_MSG -q "$@"; }

shoot() {
    theme=$1
    case $theme in
        phosphor-green) fg='#33ff66' bg='#010803' ;;
        sprawl-noir) fg='#b9eaff' bg='#070b11' ;;
    esac
    xt="xterm -bg '$bg' -fg '$fg' -fa Monospace -fs 10 -b 6"
    mkdir -p "$XDG_CONFIG_HOME/deckwm"
    cat >"$XDG_CONFIG_HOME/deckwm/profile" <<EOF
app term class XTerm exec $xt -T '~/src/deckwm' -e sh -c 'cd /usr/share && ls -la | head -40; sleep 600'
app log class XTerm exec $xt -T 'build log' -e sh -c 'for i in \$(seq 1 30); do echo "cc -O2 -c src/f\$i.c"; done; sleep 600'
app mail class Mail exec sleep 600
node 1,1 name main h[ term 55% v[ log mail ] ]
focus 1,1
profile timeout 60
EOF
    printf 'theme %s\nlock idle 10\n' "$theme" >"$CFG"
    rm -f "$XDG_STATE_HOME/deckwm/last-boot"
    start_wm -c "$CFG"
    sleep 1.6
    msg screenshot "$OUT/boot-$theme.ppm"
    msg diag
    sleep 0.6
    msg screenshot "$OUT/boot-$theme-diag.ppm"
    xdotool key Escape
    sleep 0.3
    msg snapshot
    sleep 0.3
    msg screenshot "$OUT/boot-$theme-snapshot.ppm"
    pkill -f "xterm -bg" 2>/dev/null
    pkill -x sleep 2>/dev/null
    stop_wm
    rm -f "$XDG_CONFIG_HOME/deckwm/profile"*
    sleep 0.3

    # A seen boot with a mistake in the config: the panel shows anyway.
    printf 'theme %s\nlock idle 10\nbindsim $mod+q kill\nnode 2,1 h[ web ]\n' "$theme" \
        >"$CFG"
    start_wm -c "$CFG"
    sleep 1.2
    msg screenshot "$OUT/boot-$theme-fail.ppm"
    stop_wm
    sleep 0.3
}

shoot phosphor-green
shoot sprawl-noir
exec 8>&-
kill "$LOGIND" "$(cat "$DECKWM_TEST_TMP/ses.pid")" "$(cat "$DECKWM_TEST_TMP/sys.pid")" 2>/dev/null
echo "screenshots in $OUT"
