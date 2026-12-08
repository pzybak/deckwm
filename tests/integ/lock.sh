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
expect_eq "$(l idle_timer)" false "no idle timer with lock idle 0"
expect_eq "$(l paused)" false "not paused before locking"
expect_eq "$(l sampling)" true "status sampled before locking"
frames() { $DECKWM_MSG -f compositor.frames get_diag; }
resumes() { v=$($DECKWM_MSG -f compositor.redraws.by.resume get_diag 2>/dev/null) || v=0; echo "$v"; }

# --- Lock with the key; the idle screen comes up first.
xdotool key super+Escape
wait_until locked || fail "Super+Escape did not lock"
logind_said "lockedhint 1" || fail "LockedHint not set"
wait_until pgrep -x saver_deckwm || fail "no idle screen (saver_deckwm)"
expect_eq "$(state failures)" 0 "fresh lock state"
sleep 0.5
"$DECKWM_TESTCLIENT" --grab-root "$shot" || fail "cannot grab the screen"
expect_eq "$(pixel 2 2)" 010803 "idle screen background (phosphor)"

# --- While locked nothing is sampled or drawn (the clock ticks every
# second and the status every 2 s otherwise).
expect_eq "$(l paused)" true "paused while locked"
expect_eq "$(l sampling)" false "status timer stopped while locked"
expect_eq "$($DECKWM_MSG -f compositor.paused get_diag)" true "compositor paused"
expect_eq "$(l watch)" pidfd "xsecurelock watched through a pidfd"
f0=$(frames)
r0=$(resumes)
sleep 2.5
expect_eq "$(frames)" "$f0" "frames drawn while locked"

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
# Unlocked: sampling again, and the whole screen redrawn once.
expect_eq "$(l paused)" false "not paused after unlocking"
expect_eq "$(l sampling)" true "status sampled after unlocking"
expect_eq "$($DECKWM_MSG -f compositor.paused get_diag)" false "compositor running again"
wait_until sh -c "[ \"\$($DECKWM_MSG -f compositor.frames get_diag)\" -gt $f0 ]" ||
    fail "nothing drawn after unlocking"
[ "$(resumes)" -gt "$r0" ] || fail "no whole redraw after unlocking"

# --- logind: sleep waits until the lock is up.
echo sleep >&8
logind_said released || fail "sleep inhibitor not released"
locked || fail "not locked before sleep"
expect_eq "$(l reason)" sleep "locked for sleep"
expect_eq "$(l sleep_inhibitor)" false "inhibitor given up for sleep"
# A slow logind right after waking must not freeze deckwm: the new
# inhibitor is asked for without waiting.
echo hold >&8
echo wake >&8
wait_until sh -c "[ \$(grep -c 'inhibit sleep delay' '$DECKWM_TEST_TMP/logind.out') -ge 2 ]" ||
    fail "no new inhibitor after waking"
dbg_is prompt 1 || fail "no prompt after waking"
expect_eq "$(l inhibitor_pending)" true "waiting for logind's answer"
expect_eq "$(l sleep_inhibitor)" false "no inhibitor before logind answers"
echo answer >&8
wait_until sh -c "[ \"\$($DECKWM_MSG -f lock.sleep_inhibitor get_diag)\" = true ]" ||
    fail "inhibitor not kept once logind answered"
expect_eq "$(l inhibitor_pending)" false "answer seen"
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
