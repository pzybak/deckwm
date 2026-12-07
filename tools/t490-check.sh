#!/bin/sh
# deckwm on the real laptop: what the GPU path, compositor, lock and
# session report, frame times with effects on and off, an idle-lock test,
# and a short list of things to try by hand. Run it in a terminal inside
# a deckwm session. It installs nothing and changes nothing for good (the
# idle test uses a temporary preview of your config).
#
#   sh tools/t490-check.sh [report-file]
#
# For frame times that include the GPU's work, start deckwm with
# DECKWM_FRAME_TIMING=1 (e.g. in ~/.xinitrc: DECKWM_FRAME_TIMING=1 exec deckwm).
set -u
REPORT=${1:-"$HOME/deckwm-t490-report.txt"}
MSG=${DECKWM_MSG:-deckwm-msg}
d() { $MSG -f "$1" get_diag 2>/dev/null; }
# An answer from the terminal; empty (skip) when there is none.
tty_read() { (read -r line </dev/tty && printf '%s' "$line") 2>/dev/null; }
say() { printf '%s\n' "$*" | tee -a "$REPORT"; }
section() { say ""; say "== $*"; }

$MSG -q get_version 2>/dev/null || {
    echo "deckwm isn't answering on DISPLAY=${DISPLAY:-?}; run this inside a deckwm session." >&2
    exit 1
}
: >"$REPORT"
section "system"
say "date      $(date -Is)"
say "kernel    $(uname -sr)"
say "deckwm    $($MSG -f version get_version)"
say "distro    $(. /etc/os-release 2>/dev/null; echo "${PRETTY_NAME:-?}")"
say "cpu       $(sed -n 's/^model name[[:space:]]*: //p' /proc/cpuinfo | head -n 1)"
say "session   XDG_SESSION_TYPE=${XDG_SESSION_TYPE:-?} XDG_SESSION_ID=${XDG_SESSION_ID:-?}"

section "compositor"
say "renderer  $(d compositor.renderer)"
say "textures  $(d compositor.backend)   (pixmap = zero-copy DRI3, copy = shm fallback)"
say "timing    $(d compositor.timing)    (gpu = includes GPU work)"
say "effects   enabled=$(d compositor.effects.enabled) unavailable=$(d compositor.effects.unavailable)"

section "outputs"
n=$($MSG -n outputs get_outputs)
i=0
while [ "$i" -lt "$n" ]; do
    o() { $MSG -f "outputs.$i.$1" get_outputs; }
    say "$(o name)  $(o rect.w)x$(o rect.h)  $(o mm_w)x$(o mm_h) mm  $(o dpi) dpi  scale $(o scale)"
    i=$((i + 1))
done

section "boot checks"
n=$($MSG -n boot.checks get_diag)
i=0
while [ "$i" -lt "$n" ]; do
    say "$(printf '%-5s %-11s %s' "$(d "boot.checks.$i.state")" "$(d "boot.checks.$i.label")" \
        "$(d "boot.checks.$i.text")")"
    i=$((i + 1))
done

section "status"
s() { $MSG -f "$1" get_status 2>/dev/null; }
say "battery   $(s battery.percent)% $(s battery.state), $(s battery.minutes_left) min, $(s battery.watts) W"
say "wifi      $(s wifi.iface) ssid=\"$(s wifi.ssid)\" $(s wifi.signal_dbm) dBm"
say "backlight $(s backlight)%   volume $(s volume.percent)% muted=$(s volume.muted)"
say "lock      logind=$(d lock.logind) sleep_inhibitor=$(d lock.sleep_inhibitor) idle_ms=$(d lock.idle_ms)"
say "notify    serving=$(d notifications.serving)"

# --- Frame times over a fixed workload, effects on and off.
# The compositor keeps a running count and average; the workload's average
# is worked out from the totals before and after.
totals() { echo "$(d compositor.frames) $(d compositor.avg_ms)"; }
workload() {
    for k in 1 2 3 4 5 6; do
        $MSG -q jack right; sleep 0.35
        $MSG -q jack left; sleep 0.35
    done
    $MSG -q console; sleep 0.6; $MSG -q console; sleep 0.4
    $MSG -q map; sleep 0.6; $MSG -q map; sleep 0.4
    $MSG -q osd volume; sleep 1.0
    $MSG -q osd brightness; sleep 1.0
}
measure() {
    before=$(totals)
    workload
    after=$(totals)
    echo "$before $after" | awk '{
        f = $3 - $1; t = $3 * $4 - $1 * $2
        if (f > 0) printf "%d frames, average %.2f ms", f, t / f; else printf "no frames"
    }'
}
section "frame times (budget: under 4 ms at 1080p with effects)"
say "Watch the screen: deckwm switches nodes and opens the console, map and readout."
was=$(d compositor.effects.enabled)
$MSG -q effects on; sleep 0.5
on=$(measure)
$MSG -q effects off; sleep 0.5
off=$(measure)
[ "$was" = true ] && $MSG -q effects on || $MSG -q effects off
say "effects on   $on"
say "effects off  $off"
say "worst frame since deckwm started: $(d compositor.max_ms | awk '{ printf "%.1f", $1 }') ms"
[ "$(d compositor.timing)" = gpu ] ||
    say "note: timing is cpu-only; start deckwm with DECKWM_FRAME_TIMING=1 for GPU-inclusive times"

# --- Idle lock: a preview of your config with `lock idle 1`.
ask() {
    printf '%s [y/n/s=skip] ' "$1"
    a=$(tty_read)
    case $a in y|Y) r=yes ;; n|N) r=NO ;; *) r=skipped ;; esac
    say "$(printf '%-48s %s' "$1" "$r")"
    if [ "$r" = NO ]; then
        printf '  what happened? '
        why=$(tty_read)
        say "  -> $why"
    fi
}
section "idle lock"
cfg=${XDG_CONFIG_HOME:-$HOME/.config}/deckwm/config
if [ "$(d lock.idle_ms)" = "-1" ]; then
    say "deckwm was built without xcb-screensaver: no idle locking (rebuild with libxcb's screensaver)"
elif [ -f "$cfg" ]; then
    printf 'Test the idle lock now? It locks after 1 minute without input; unlock as usual. [y/N] '
    a=$(tty_read)
    if [ "$a" = y ] || [ "$a" = Y ]; then
        tmp="$cfg.t490-idle"
        { cat "$cfg"; echo "lock idle 1"; } >"$tmp"
        $MSG -q preview "$tmp"
        echo "Don't touch the keyboard or mouse for 75 seconds..."
        sleep 75
        locked=$(d lock.locked)
        say "locked after 1 minute idle: $locked"
        echo "Unlock now if it locked; then press Enter here."
        tty_read >/dev/null
        $MSG -q preview off
        rm -f "$tmp"
    else
        say "skipped"
    fi
else
    say "skipped: no config of your own at $cfg"
fi

section "by hand"
echo "Try each and answer y (works), n (doesn't) or s (skip)."
ask "Super+Escape locks; a wrong password is refused"
ask "the right password unlocks"
ask "the screen turns off ~60 s after locking"
ask "closing the lid locks before sleep; opening asks"
ask "systemctl suspend, then wake: it's locked"
ask "brightness keys change it, with the readout"
ask "volume keys up to 150%, mute, mic mute"
ask "Wi-Fi key turns the radio off and on"
ask "the bar shows the Wi-Fi network name"
ask "tray icons (nm-applet, etc.) show and click"
ask "notify-send shows a card; clicking opens it"
ask "display key with an external monitor: layouts work"
ask "fullscreen video plays smoothly"
ask "the deck console finds and launches apps"
ask "text looks the right size on the 14\" panel"

section "full diagnostics (get_diag)"
$MSG get_diag >>"$REPORT"
echo ""
echo "Report written to $REPORT; paste it back."
