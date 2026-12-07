# Shared helpers for integration tests. Source with: . "$DECKWM_TEST_LIB"

fail() {
    echo "FAIL: $*" >&2
    if [ -f "$DECKWM_TEST_TMP/deckwm.log" ]; then
        echo "--- deckwm log ---" >&2
        cat "$DECKWM_TEST_TMP/deckwm.log" >&2
    fi
    exit 1
}

# start_wm [args...]: start deckwm in the background, set WM_PID.
start_wm() {
    "$DECKWM" "$@" >"$DECKWM_TEST_TMP/deckwm.log" 2>&1 &
    WM_PID=$!
    wait_for_log "started" || fail "deckwm did not start"
}

# wait_for_log PATTERN [tries]: poll the deckwm log for PATTERN.
wait_for_log() {
    tries=${2:-100}
    while [ "$tries" -gt 0 ]; do
        grep -q "$1" "$DECKWM_TEST_TMP/deckwm.log" 2>/dev/null && return 0
        kill -0 "$WM_PID" 2>/dev/null || return 1
        tries=$((tries - 1))
        sleep 0.05
    done
    return 1
}

# stop_wm: SIGTERM deckwm and require a clean exit status.
stop_wm() {
    kill -TERM "$WM_PID"
    status=0
    wait "$WM_PID" || status=$?
    [ "$status" -eq 0 ] || fail "deckwm exited with status $status"
}
