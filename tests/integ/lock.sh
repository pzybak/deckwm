# Locking: xsecurelock with deckwm's helpers, the password prompt (a fake
# PAM module that accepts "letmein"), failed tries, Caps Lock, the idle
# screen, logind (sleep and lock-session) and screen-saver inhibitors.
. "$DECKWM_TEST_LIB"
command -v xsecurelock >/dev/null || { echo "xsecurelock not installed; skipping"; exit 77; }

l() { $DECKWM_MSG -f "lock.$1" get_diag; }
cmd() {
    $DECKWM_MSG "$@" >/dev/null 2>"$DECKWM_TEST_TMP/cmd.err" ||
        fail "command failed: $* ($(cat "$DECKWM_TEST_TMP/cmd.err"))"
}
locked() { [ "$($DECKWM_MSG -f lock.locked get_diag)" = true ]; }
unlocked() { wait_until sh -c "[ \"\$($DECKWM_MSG -f lock.locked get_diag)\" = false ]"; }
DBG="$DECKWM_TEST_TMP/lockdbg"
dbg() { sed -n "s/^$1 //p" "$DBG" 2>/dev/null; }
dbg_is() { wait_until sh -c "[ \"\$(sed -n 's/^$1 //p' '$DBG' 2>/dev/null)\" = '$2' ]"; }
state() { sed -n "s/^$1 //p" "$XDG_RUNTIME_DIR/deckwm/lock-state"; }
shot="$DECKWM_TEST_TMP/root.ppm"
pixel() { "$DECKWM_TESTCLIENT" --pixel "$shot" "$1" "$2"; }

# A PAM stand-in speaking xsecurelock's authproto: asks once, accepts
# "letmein".
cat >"$DECKWM_TEST_TMP/authproto_fake" <<'EOF'
#!/bin/sh
printf 'P 9\nPassword:\n'
read -r head
read -r pw
[ "$head" = "p ${#pw}" ] && [ "$pw" = letmein ] && exit 0
printf 'e 22\nAuthentication failure\n'
exit 1
EOF
chmod +x "$DECKWM_TEST_TMP/authproto_fake"
export XSECURELOCK_AUTHPROTO="$DECKWM_TEST_TMP/authproto_fake"
export DECKWM_LOCK_DEBUG="$DBG"

# Buses: a session bus, and a "system" bus with a fake logind.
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
    pkill -f "xsecurelock" 2>/dev/null
    kill "$LOGIND" "$(cat "$DECKWM_TEST_TMP/ses.pid")" "$(cat "$DECKWM_TEST_TMP/sys.pid")" 2>/dev/null
}
trap cleanup EXIT
wait_until grep -q ready "$DECKWM_TEST_TMP/logind.out" || fail "fake logind did not start"
logind_said() { wait_until grep -q "$1" "$DECKWM_TEST_TMP/logind.out"; }

printf 'effects no\nlock idle 0\nbindsym Mod4+Escape lock\n' >"$DECKWM_TEST_TMP/cfg"
start_wm -c "$DECKWM_TEST_TMP/cfg"
sleep 0.3
expect_eq "$(l logind)" true "talking to logind"
expect_eq "$(l session)" /org/freedesktop/login1/session/test "our session"
logind_said "inhibit sleep delay" || fail "no sleep delay inhibitor"
expect_eq "$(l sleep_inhibitor)" true "holding the sleep inhibitor"
expect_eq "$(l screensaver_service)" true "serving org.freedesktop.ScreenSaver"

# --- Lock with the key; the idle screen comes up first.
xdotool key super+Escape
wait_until locked || fail "Super+Escape did not lock"
logind_said "lockedhint 1" || fail "LockedHint not set"
wait_until pgrep -x saver_deckwm || fail "no idle screen (saver_deckwm)"
expect_eq "$(state failures)" 0 "fresh lock state"
sleep 0.5
"$DECKWM_TESTCLIENT" --grab-root "$shot" || fail "cannot grab the screen"
expect_eq "$(pixel 2 2)" 010803 "idle screen background (phosphor)"

# --- A key brings up the prompt; a wrong password counts and stays locked.
xdotool key BackSpace
dbg_is prompt 1 || fail "no password prompt"
expect_eq "$(dbg empty)" 1 "empty field"
xdotool type --delay 30 nope
dbg_is empty 0 || fail "typing not seen"
c1=$(dbg cells)
xdotool key BackSpace
sleep 0.2
[ "$(dbg cells)" != "$c1" ] || fail "indicator did not change on backspace"
xdotool key Return
wait_until sh -c "[ \"\$(sed -n 's/^failures //p' '$XDG_RUNTIME_DIR/deckwm/lock-state')\" = 1 ]" ||
    fail "failed try not counted"
locked || fail "unlocked with a wrong password"

# --- Caps Lock shows; Escape goes back to the idle screen.
sleep 2
xdotool key BackSpace
dbg_is prompt 1
dbg_is failures 1 || fail "failure count not shown"
xdotool key Caps_Lock
dbg_is caps 1 || fail "Caps Lock not shown"
xdotool key Caps_Lock
dbg_is caps 0 || fail "Caps Lock off not shown"
"$DECKWM_TESTCLIENT" --grab-root "$shot"
xdotool key Escape
wait_until sh -c "! pgrep -x auth_deckwm" || fail "Escape did not close the prompt"
locked || fail "Escape unlocked"

# --- The right password unlocks.
xdotool key BackSpace
dbg_is prompt 1
xdotool type --delay 30 letmein
xdotool key Return
unlocked || fail "right password did not unlock"
logind_said "lockedhint 0" || fail "LockedHint not cleared"

# --- logind: sleep waits until the lock is up.
echo sleep >&8
logind_said released || fail "sleep inhibitor not released"
locked || fail "not locked before sleep"
expect_eq "$(l reason)" sleep "locked for sleep"
echo wake >&8
logind_said "inhibit sleep delay" || fail "no new inhibitor after waking"
dbg_is prompt 1 || fail "no prompt after waking"
xdotool type --delay 30 letmein
xdotool key Return
unlocked || fail "unlock after sleep"
# loginctl lock-session
echo lock >&8
wait_until locked || fail "lock-session did not lock"
expect_eq "$(l reason)" loginctl "locked by lock-session"
xdotool key BackSpace
dbg_is prompt 1
xdotool type --delay 30 letmein
xdotool key Return
unlocked

# --- Inhibitors: a video player keeps the screen awake until it quits.
$DECKWM_NOTIFY --inhibit vlc >/dev/null &
inh=$!
wait_until sh -c "$DECKWM_MSG get_diag | grep -q '\"inhibitors\":\[\"vlc\"\]'" || fail "inhibitor not seen"
kill "$inh"
wait_until sh -c "$DECKWM_MSG get_diag | grep -q '\"inhibitors\":\[\]'" || fail "inhibitor not dropped"
stop_wm
