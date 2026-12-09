# Laptop keys: volume, mic, brightness, the Wi-Fi radio and the display
# key, and the readout that shows what the system reports afterwards.
. "$DECKWM_TEST_LIB"

o() { $DECKWM_MSG -f "osd.$1" get_diag; }
cmd() {
    $DECKWM_MSG "$@" >/dev/null 2>"$DECKWM_TEST_TMP/cmd.err" ||
        fail "command failed: $* ($(cat "$DECKWM_TEST_TMP/cmd.err"))"
}
shown() { wait_until sh -c "[ \"\$($DECKWM_MSG -f osd.visible get_diag)\" = true ]"; }
gone() { wait_until sh -c "[ \"\$($DECKWM_MSG -f osd.visible get_diag)\" = false ]"; }
shot="$DECKWM_TEST_TMP/shot.ppm"
pixel() { "$DECKWM_TESTCLIENT" --pixel "$shot" "$1" "$2"; }

# A fake ThinkPad: two backlights (the firmware one wins), a Wi-Fi radio
# on a fake /dev/rfkill, and stand-ins for brightnessctl, rfkill, xrandr.
SYS="$DECKWM_TEST_TMP/sys"
BL="$SYS/sys/class/backlight"
mkdir -p "$BL/acpi_video0" "$BL/intel_backlight" "$SYS/dev"
printf 'raw\n' >"$BL/acpi_video0/type"
printf '10\n' >"$BL/acpi_video0/max_brightness"
printf '3\n' >"$BL/acpi_video0/brightness"
printf 'firmware\n' >"$BL/intel_backlight/type"
printf '1000\n' >"$BL/intel_backlight/max_brightness"
printf '400\n' >"$BL/intel_backlight/brightness"
mkfifo "$SYS/dev/rfkill"
export DECKWM_SYSROOT="$SYS"
BIN="$DECKWM_TEST_TMP/bin"
mkdir -p "$BIN"
cat >"$BIN/brightnessctl" <<EOF
#!/bin/sh
# brightnessctl -q -d DEV -n1 set N%+|N%-
echo "\$@" >>"$DECKWM_TEST_TMP/brightnessctl.args"
dev=\$3 amount=\$6
f="$BL/\$dev/brightness"; max=\$(cat "$BL/\$dev/max_brightness")
cur=\$(cat "\$f"); pct=\${amount%%%*}
case \$amount in *+) cur=\$((cur + max * pct / 100)) ;; *-) cur=\$((cur - max * pct / 100)) ;; esac
[ \$cur -gt \$max ] && cur=\$max; [ \$cur -lt 1 ] && cur=1
echo \$cur >"\$f"
EOF
printf '#!/bin/sh\necho "$@" >>"%s/rfkill.args"\n' "$DECKWM_TEST_TMP" >"$BIN/rfkill"
printf '#!/bin/sh\necho "$@" >>"%s/xrandr.args"\n' "$DECKWM_TEST_TMP" >"$BIN/xrandr"
chmod +x "$BIN"/*
export PATH="$BIN:$PATH"
printf 'eDP-1,HDMI-1\n' >"$DECKWM_TEST_TMP/outputs"
export DECKWM_TEST_OUTPUTS="$DECKWM_TEST_TMP/outputs"
# The sound server, if this machine has one (WSLg does).
have_pulse=0
[ -n "${PULSE_SERVER:-}" ] && [ -S "${PULSE_SERVER#unix:}" ] && have_pulse=1

# Keep the radio's write end open so deckwm's reads see events.
exec 7<>"$SYS/dev/rfkill"
radio() { printf "\\000\\000\\000\\000\\001\\$1\\$2\\000" >&7; }
radio 000 000 # ADD, on: noted, no readout

printf 'effects no\nosd timeout 600\n' >"$DECKWM_TEST_TMP/cfg"
start_wm -c "$DECKWM_TEST_TMP/cfg"
sleep 0.3
expect_eq "$(o visible)" false "nothing shown at start"
expect_eq "$(o backlight)" intel_backlight "firmware backlight preferred"
expect_eq "$(o radios)" 1 "the radio from /dev/rfkill"

# --- Brightness: brightnessctl does it, the readout shows the result.
cmd brightness up
shown || fail "no readout for brightness"
expect_eq "$(o kind)" brightness "brightness readout"
wait_until grep -q -- "-q -d intel_backlight -n1 set 5%+" "$DECKWM_TEST_TMP/brightnessctl.args" ||
    fail "brightnessctl args: $(cat "$DECKWM_TEST_TMP/brightnessctl.args")"
wait_until sh -c "[ \"\$($DECKWM_MSG -f osd.value get_diag)\" = 45% ]" ||
    fail "readout not updated to 45%: $(o value)"
expect_eq "$(o level)" 45 "meter level"
expect_eq "$(o line1)" "PANEL ░ intel_backlight" "device named"
# Where and how it looks: bottom centre of the work area, tag block lit.
cmd screenshot "$shot"
rx=$(o rect.x) ry=$(o rect.y) rw=$(o rect.w) rh=$(o rect.h)
expect_eq $((rx + rw / 2)) $(( $(wa x) + $(wa w) / 2 )) "centred"
[ $((ry + rh)) -le $(( $(wa y) + $(wa h) )) ] && [ $((ry + rh)) -gt $(( $(wa y) + $(wa h) - 100 )) ] ||
    fail "not at the bottom: y=$ry h=$rh"
expect_eq "$(pixel $((rx + 3)) $((ry + rh / 2)))" 33ff66 "tag block"
# It goes away after the timeout; another press brings it back.
gone || fail "readout did not time out"
cmd brightness down 10
shown || fail "no readout for brightness down"
wait_until sh -c "[ \"\$($DECKWM_MSG -f osd.value get_diag)\" = 35% ]" || fail "down 10: $(o value)"
gone

# --- Wi-Fi: rfkill toggles; the readout follows the kernel's event.
cmd wifi toggle
wait_until grep -q "toggle wlan" "$DECKWM_TEST_TMP/rfkill.args" || fail "rfkill not run"
sleep 0.2
expect_eq "$(o visible)" false "no readout before the radio changes"
radio 002 001 # CHANGE, soft-blocked
shown || fail "no readout when the radio went off"
expect_eq "$(o kind)" wifi "wifi readout"
expect_eq "$(o badge)" OFF "radio off"
gone
radio 002 000 # back on
shown || fail "no readout when the radio came back"
expect_eq "$(o value)" ON "radio on"
gone

# --- Display key: a picker of layouts, carried out by xrandr.
cmd display
wait_until sh -c "[ \"\$($DECKWM_MSG -f console.open get_diag)\" = true ]" || fail "no picker"
expect_eq "$($DECKWM_MSG -f console.total get_diag)" 6 "five layouts for HDMI-1 and panel only"
xdotool type --delay 15 mirror
sleep 0.1
xdotool key Return
wait_until test -s "$DECKWM_TEST_TMP/xrandr.args" || fail "xrandr not run"
expect_eq "$(cat "$DECKWM_TEST_TMP/xrandr.args")" \
    "--output eDP-1 --auto --output HDMI-1 --auto --same-as eDP-1" "mirror layout"
# Only the panel: say so instead of a one-item picker.
printf 'eDP-1\n' >"$DECKWM_TEST_TMP/outputs"
cmd display
shown || fail "no readout for a lone panel"
expect_eq "$(o line2)" "no external display connected" "lone panel explained"
gone

# --- Volume and mic through the sound server.
if [ "$have_pulse" = 1 ]; then
    wait_until sh -c "[ \"\$($DECKWM_MSG -f volume.known get_status)\" = true ]" ||
        fail "no sound server"
    before=$($DECKWM_MSG -f volume.percent get_status)
    cmd volume up
    shown || fail "no volume readout"
    expect_eq "$(o kind)" volume "volume readout"
    want=$(( (before / 5 + 1) * 5 ))
    [ "$want" -gt 150 ] && want=150
    wait_until sh -c "[ \"\$($DECKWM_MSG -f volume.percent get_status)\" = $want ]" ||
        fail "volume up: $($DECKWM_MSG -f volume.percent get_status), want $want"
    o value | grep -q "^$want%" || fail "readout value $(o value)"
    cmd volume down
    cmd volume mute
    wait_until sh -c "[ \"\$($DECKWM_MSG -f osd.badge get_diag)\" = MUTED ]" || fail "no MUTED"
    cmd volume mute
    wait_until sh -c "[ \"\$($DECKWM_MSG -f volume.muted get_status)\" = false ]" ||
        fail "unmute"
    cmd volume mic-mute
    expect_eq "$(o kind)" mic "mic readout"
    cmd volume mic-mute
    gone
    # The cap: 150% at most.
    i=0
    while [ $i -lt 32 ]; do $DECKWM_MSG -q volume up; i=$((i + 1)); done
    wait_until sh -c "[ \"\$($DECKWM_MSG -f volume.percent get_status)\" = 150 ]" ||
        fail "not capped at 150: $($DECKWM_MSG -f volume.percent get_status)"
    expect_eq "$(o value)" "150% max" "cap explained"
    # Back to about where it was.
    while [ "$($DECKWM_MSG -f volume.percent get_status)" -gt "$before" ]; do
        $DECKWM_MSG -q volume down
        sleep 0.05
    done
    # Changes deckwm doesn't show (the output's monitor source) don't
    # reach the WM; each update that does is logged ("volume: 45%").
    sleep 0.5
    updates() { grep -c 'volume: [0-9]' "$DECKWM_TEST_TMP/deckwm.log"; }
    n0=$(updates)
    "$DECKWM_PULSE_TEST" monitor-mute 1 || fail "cannot mute the monitor source"
    "$DECKWM_PULSE_TEST" monitor-mute 0 || fail "cannot unmute the monitor source"
    sleep 0.5
    expect_eq "$(updates)" "$n0" "volume updates for the monitor source"
    cmd volume mute
    wait_until sh -c "[ \$(grep -c 'volume: [0-9]' '$DECKWM_TEST_TMP/deckwm.log') -gt $n0 ]" ||
        fail "muting was not passed on"
    cmd volume mute
    wait_until sh -c "[ \"\$($DECKWM_MSG -f volume.muted get_status)\" = false ]" || fail "unmute"
fi

# Issue #8: the backlight readout is repainted only when what it shows
# changes, and only its own area.
asks() { $DECKWM_MSG get_diag | grep -o "\"$1\":[0-9]*" | cut -d: -f2; }
printf 'effects no\nbar seconds no\nosd timeout 5000\n' >"$DECKWM_TEST_TMP/cfg"
cmd reload
cmd osd brightness
shown || fail "no brightness readout"
sleep 0.2
a0=$(asks laptop.c)
sleep 0.5
# Before the fix: a whole redraw every 50 ms (about 10 here).
expect_eq "$(asks laptop.c)" "$a0" "readout repainted while the backlight held still"
p0=$($DECKWM_MSG -f compositor.redraws.partial get_diag)
printf '700\n' >"$BL/intel_backlight/brightness"
tries=0
while [ "$(asks laptop.c)" = "$a0" ] && [ $tries -lt 20 ]; do sleep 0.05; tries=$((tries + 1)); done
[ "$(asks laptop.c)" != "$a0" ] || fail "readout not repainted when the backlight changed"
sleep 0.2
p1=$($DECKWM_MSG -f compositor.redraws.partial get_diag)
[ "$p1" -gt "$p0" ] || fail "the readout's change was not a partial redraw ($p0 -> $p1)"
expect_eq "$(o value)" 70% "new backlight value"
# A comparison that doesn't count gets a new backlight value.
bl=700
dim() {
    a=$(asks laptop.c)
    bl=$((bl - 50))
    printf '%s\n' "$bl" >"$BL/intel_backlight/brightness"
    t=0
    while [ "$(asks laptop.c)" = "$a" ] && [ $t -lt 20 ]; do sleep 0.05; t=$((t + 1)); done
}
screen_matches_redraw "readout" dim
expect_eq "$(o visible)" true "still shown"

# Readout at the top when configured; bad arguments are refused.
printf 'effects no\nosd position top\nosd timeout 600\n' >"$DECKWM_TEST_TMP/cfg"
cmd reload
cmd osd brightness
shown
[ "$(o rect.y)" -lt $(( $(wa y) + 100 )) ] || fail "not at the top: $(o rect.y)"
$DECKWM_MSG -q volume sideways && fail "volume accepted a bad argument"
$DECKWM_MSG -q brightness up 500 && fail "brightness accepted a 500% step"
expect_eq "$(o brightness_via)" brightnessctl "no logind: brightnessctl"
stop_wm

# --- With a logind session: Session.SetBrightness, no brightnessctl
# needed. A "system" bus with a fake logind that writes the fake sysroot.
for b in ses sys; do
    dbus-daemon --session --fork --print-address=3 --print-pid=4 \
        3>"$DECKWM_TEST_TMP/$b.addr" 4>"$DECKWM_TEST_TMP/$b.pid"
done
export DBUS_SESSION_BUS_ADDRESS="$(cat "$DECKWM_TEST_TMP/ses.addr")"
export DBUS_SYSTEM_BUS_ADDRESS="$(cat "$DECKWM_TEST_TMP/sys.addr")"
mkfifo "$DECKWM_TEST_TMP/logind.in"
"$DECKWM_FAKE_LOGIND" <"$DECKWM_TEST_TMP/logind.in" >"$DECKWM_TEST_TMP/logind.out" &
LOGIND=$!
exec 8>"$DECKWM_TEST_TMP/logind.in"
cleanup() {
    kill "$LOGIND" "$(cat "$DECKWM_TEST_TMP/ses.pid")" "$(cat "$DECKWM_TEST_TMP/sys.pid")" 2>/dev/null
}
trap cleanup EXIT
wait_until grep -q ready "$DECKWM_TEST_TMP/logind.out" || fail "fake logind did not start"
mv "$BIN/brightnessctl" "$DECKWM_TEST_TMP/brightnessctl"
: >"$DECKWM_TEST_TMP/brightnessctl.args"
printf '400\n' >"$BL/intel_backlight/brightness"
printf 'effects no\nosd timeout 600\n' >"$DECKWM_TEST_TMP/cfg"
start_wm -c "$DECKWM_TEST_TMP/cfg"
sleep 0.3
expect_eq "$(o brightness_via)" logind "logind sets the brightness"
cmd brightness up
wait_until grep -q "brightness backlight intel_backlight 450" "$DECKWM_TEST_TMP/logind.out" ||
    fail "SetBrightness not called: $(cat "$DECKWM_TEST_TMP/logind.out")"
wait_until sh -c "[ \"\$($DECKWM_MSG -f osd.value get_diag)\" = 45% ]" ||
    fail "logind: readout not updated to 45%: $(o value)"
# Two presses before logind answers still make two steps.
$DECKWM_MSG -q brightness up
$DECKWM_MSG -q brightness up
wait_until grep -q "brightness backlight intel_backlight 550" "$DECKWM_TEST_TMP/logind.out" ||
    fail "two presses: $(tail -n 3 "$DECKWM_TEST_TMP/logind.out")"
wait_until sh -c "[ \"\$(cat '$BL/intel_backlight/brightness')\" = 550 ]" || fail "not at 550"
# Never fully dark: the floor is 1, as brightnessctl -n1 kept it.
printf '20\n' >"$BL/intel_backlight/brightness"
sleep 0.2
cmd brightness down 10
wait_until grep -q "brightness backlight intel_backlight 1$" "$DECKWM_TEST_TMP/logind.out" ||
    fail "floor: $(tail -n 1 "$DECKWM_TEST_TMP/logind.out")"
cmd brightness up 10
wait_until grep -q "brightness backlight intel_backlight 101$" "$DECKWM_TEST_TMP/logind.out" ||
    fail "up from the floor: $(tail -n 1 "$DECKWM_TEST_TMP/logind.out")"
[ -s "$DECKWM_TEST_TMP/brightnessctl.args" ] && fail "brightnessctl ran with logind there"
# Neither logind nor brightnessctl: said so, not a silent no-op.
echo deny >&8
sleep 0.1
cmd brightness up
wait_until grep -q "brightness denied" "$DECKWM_TEST_TMP/logind.out" || fail "deny not seen"
wait_for_log "logind won't set the brightness" || fail "refusal not logged"
$DECKWM_MSG -q brightness up 2>/dev/null && fail "brightness up worked with nothing to do it"
# logind refused: brightnessctl from then on; the refusal is logged once.
mv "$DECKWM_TEST_TMP/brightnessctl" "$BIN/brightnessctl"
expect_eq "$(o brightness_via)" brightnessctl "fallback after logind refused"
cmd brightness up
wait_until grep -q -- "-q -d intel_backlight -n1 set 5%+" "$DECKWM_TEST_TMP/brightnessctl.args" ||
    fail "fallback: brightnessctl not run"
expect_eq "$(grep -c "logind won't set the brightness" "$DECKWM_TEST_TMP/deckwm.log")" 1 \
    "refusal logged once"
expect_eq "$(grep -c "brightness denied" "$DECKWM_TEST_TMP/logind.out")" 1 \
    "logind not asked again"
# --- The laptop keys still work while the console, the map or :diag
# has the keyboard, and leave it open.
printf 'bindsym XF86MonBrightnessUp brightness up 5\n' >>"$DECKWM_TEST_TMP/cfg"
cmd reload
sleep 0.3
for over in console:console.open:true map:map.open:true diag:boot.mode:diag; do
    name=${over%%:*} rest=${over#*:} field=${rest%%:*} want=${rest#*:}
    : >"$DECKWM_TEST_TMP/brightnessctl.args"
    cmd "$name"
    wait_until sh -c "[ \"\$($DECKWM_MSG -f $field get_diag)\" = $want ]" ||
        fail "$name did not open"
    xdotool key XF86MonBrightnessUp
    wait_until grep -q -- "set 5%+" "$DECKWM_TEST_TMP/brightnessctl.args" ||
        fail "brightness key did nothing over the $name"
    expect_eq "$($DECKWM_MSG -f "$field" get_diag)" "$want" "$name still open after the key"
    xdotool key Escape
    wait_until sh -c "! [ \"\$($DECKWM_MSG -f $field get_diag)\" = $want ]" ||
        fail "$name did not close"
done
stop_wm
exec 7>&-
exec 8>&-
