# deckwm starts on a fresh X server and exits cleanly on SIGTERM.
. "$DECKWM_TEST_LIB"

"$DECKWM" --version | grep -q '^deckwm ' || fail "--version output"

start_wm
kill -0 "$WM_PID" || fail "deckwm died after start"
stop_wm
grep -q "exiting" "$DECKWM_TEST_TMP/deckwm.log" || fail "no exit log line"
