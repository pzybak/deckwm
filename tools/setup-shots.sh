#!/bin/sh
# deckwm-setup screenshots on a simulated T490 panel: the first-run
# question, checks, keys, look, bar, laptop and review, in an xterm themed
# like phosphor-green, plus the look step's live preview of sprawl-noir.
# Run through tools/make-shots.sh setup.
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
put /etc/os-release 'PRETTY_NAME="Arch Linux"
ID=arch'
export DECKWM_SYSROOT="$SYS"
export HOME="$DECKWM_TEST_TMP/home"
export XDG_CONFIG_HOME="$HOME/.config"
unset DECKWM_NO_SETUP
SETUP="$(dirname "$DECKWM")/deckwm-setup"
# xterm in the theme's colors, about 100x30 on the panel.
export TERMINAL="$DECKWM_TEST_TMP/term"
cat >"$TERMINAL" <<'EOF'
#!/bin/sh
[ "$1" = -e ] && shift
exec xterm -tn xterm-256color -bg '#010803' -fg '#33ff66' -fa Monospace -fs 13 -b 8 -e "$@"
EOF
chmod +x "$TERMINAL"
msg() { $DECKWM_MSG -q "$@"; }
shot() { sleep 0.5; msg screenshot "$OUT/setup-$1.ppm"; }
keys() { for k in "$@"; do xdotool key "$k"; sleep 0.12; done; }

start_wm
wait_until sh -c "$DECKWM_MSG get_tree | grep -q XTerm" || fail "no wizard"
sleep 1.5
shot start
keys Down Return
shot checks
keys Tab
shot keys
keys Tab Right Right
shot look-preview
keys Left Left Down Right Down Down Right
shot look
keys Tab Down Down space
shot bar
keys Tab Right Right
shot laptop
keys Tab
shot review
keys q y
sleep 0.5
stop_wm
echo "screenshots in $OUT"
