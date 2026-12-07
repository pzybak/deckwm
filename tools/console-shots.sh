#!/bin/sh
# Deck console screenshots on a simulated T490 panel, in both themes:
# apps and windows, `:` commands, `!` shell, dmenu. Run through
# tools/make-shots.sh console.
. "$DECKWM_TEST_LIB"
OUT=${SHOTS_OUT:-/tmp/deckwm-shots}
mkdir -p "$OUT"
"$DECKWM_TESTCLIENT" --send monitor-add eDP-1 1920x1080+0+0 309x174
PATH=$(printf '%s' "$PATH" | tr ':' '\n' | grep -v '^/mnt/' | paste -sd: -)
export PATH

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
export DECKWM_SYSROOT="$SYS"

# A laptop's worth of installed apps.
export XDG_DATA_HOME="$DECKWM_TEST_TMP/data" XDG_DATA_DIRS="$DECKWM_TEST_TMP/none"
export XDG_CACHE_HOME="$DECKWM_TEST_TMP/cache"
A="$XDG_DATA_HOME/applications"
mkdir -p "$A" "$XDG_CACHE_HOME/deckwm"
app() {
    printf '[Desktop Entry]\nType=Application\nName=%s\nExec=%s\n%s\n' "$2" "$3" "$4" >"$A/$1.desktop"
}
app firefox "Firefox" "firefox %u" "GenericName=Web Browser"
app firewall "Firewall Configuration" "firewall-config" "Terminal=true"
app fwupd "Firmware Updater" "gnome-firmware"
app gimp "GNU Image Manipulation Program" "gimp-2.10 %U" "Keywords=photo;"
app thunderbird "Thunderbird" "thunderbird %u" "Keywords=mail;"
app files "Files" "nautilus --new-window"
app kitty "kitty" "kitty"
app mpv "mpv Media Player" "mpv --player-operation-mode=pseudo-gui"
app htop "Htop" "htop" "Terminal=true"
app libre "LibreOffice Writer" "libreoffice --writer %U"
app pavu "Volume Control" "pavucontrol"
app keepass "KeePassXC" "keepassxc"
printf '31\tapp:firefox.desktop\n12\tapp:kitty.desktop\n9\tsh:htop\n4\tsh:htop -d 5\n2\tsh:nmtui\n' \
    >"$XDG_CACHE_HOME/deckwm/history"

msg() { $DECKWM_MSG -q "$@"; }
typ() { xdotool type --delay 20 -- "$1"; sleep 0.3; }

shoot() {
    theme=$1
    case $theme in
        phosphor-green) fg='#33ff66' bg='#010803' ;;
        sprawl-noir) fg='#b9eaff' bg='#070b11' ;;
    esac
    printf 'theme %s\n' "$theme" >"$DECKWM_TEST_TMP/cfg"
    start_wm -c "$DECKWM_TEST_TMP/cfg"
    msg name comms
    xt() { xterm -bg "$bg" -fg "$fg" -fa Monospace -fs 10 -b 6 "$@" >/dev/null 2>&1 & }
    xt -T "~/src/deckwm" -e sh -c 'cd /usr/share && ls -la | head -40; sleep 600'
    sleep 0.6
    msg jack right
    "$DECKWM_TESTCLIENT" --class firefox --title "deckwm issues - Mozilla Firefox" >/dev/null &
    sleep 0.6
    msg name mail
    msg jack left
    sleep 0.5

    msg console
    typ fir
    msg screenshot "$OUT/console-$theme-apps.ppm"
    xdotool key Escape
    msg console
    sleep 0.4
    msg screenshot "$OUT/console-$theme-empty.ppm"
    xdotool key Escape
    msg console command
    typ "jack 5"
    msg screenshot "$OUT/console-$theme-command.ppm"
    xdotool key Escape
    msg console shell
    typ "ht"
    msg screenshot "$OUT/console-$theme-shell.ppm"
    xdotool key Escape
    printf 'eDP-1\nHDMI-1\nDP-1\nmirror\n' | $DECKWM_MSG console dmenu -p "display:" >/dev/null &
    sleep 0.5
    typ "dp"
    msg screenshot "$OUT/console-$theme-dmenu.ppm"
    xdotool key Escape
    sleep 0.2
    pkill -f "xterm -bg" 2>/dev/null
    pkill -f -- "--class firefox" 2>/dev/null
    stop_wm
    sleep 0.3
}

shoot phosphor-green
shoot sprawl-noir
echo "screenshots in $OUT"
