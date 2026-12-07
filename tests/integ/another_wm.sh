# A second deckwm on the same display must refuse to start.
. "$DECKWM_TEST_LIB"

start_wm
status=0
"$DECKWM" >"$DECKWM_TEST_TMP/second.log" 2>&1 || status=$?
[ "$status" -ne 0 ] || fail "second WM started"
grep -q "another window manager" "$DECKWM_TEST_TMP/second.log" ||
    fail "no clear error message: $(cat "$DECKWM_TEST_TMP/second.log")"
kill -0 "$WM_PID" || fail "first WM died"
stop_wm
