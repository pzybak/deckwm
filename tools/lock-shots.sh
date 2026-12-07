#!/bin/sh
# Lock screen screenshots on a simulated T490 panel, in both themes: the
# idle screen, the prompt while typing (Caps Lock on), and after a wrong
# password. A fake PAM module stands in. Run through make-shots.sh lock.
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
cat >"$DECKWM_TEST_TMP/authproto_fake" <<'EOF'
#!/bin/sh
printf 'P 9\nPassword:\n'
read -r head
read -r pw
[ "$pw" = letmein ] && exit 0
printf 'e 22\nAuthentication failure\n'
exit 1
EOF
chmod +x "$DECKWM_TEST_TMP/authproto_fake"
export XSECURELOCK_AUTHPROTO="$DECKWM_TEST_TMP/authproto_fake"
export USER=case
grab() { "$DECKWM_TESTCLIENT" --grab-root "$OUT/$1.ppm"; }

shoot() {
    theme=$1
    printf 'theme %s\nlock idle 0\n' "$theme" >"$DECKWM_TEST_TMP/cfg"
    start_wm -c "$DECKWM_TEST_TMP/cfg"
    $DECKWM_MSG -q lock
    sleep 1.5
    grab "lock-$theme-idle"
    xdotool key BackSpace
    sleep 1
    xdotool type --delay 40 wrong
    xdotool key Return
    sleep 0.6
    grab "lock-$theme-wrong"
    sleep 2
    xdotool key BackSpace
    sleep 1
    xdotool key Caps_Lock
    xdotool type --delay 40 SECR
    sleep 0.6
    grab "lock-$theme-prompt"
    xdotool key Caps_Lock
    xdotool key ctrl+u
    xdotool type --delay 30 letmein
    xdotool key Return
    sleep 1
    stop_wm
    sleep 0.3
}

shoot phosphor-green
shoot sprawl-noir
echo "screenshots in $OUT"
