# Shared helpers for integration tests. Source with: . "$DECKWM_TEST_LIB"
#
# Environment provided by run.sh: DECKWM, DECKWM_TESTCLIENT, DISPLAY,
# DECKWM_TEST_TMP, XDG_RUNTIME_DIR.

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
    "$DECKWM" --debug "$@" >"$DECKWM_TEST_TMP/deckwm.log" 2>&1 &
    WM_PID=$!
    wait_for_log "started" || fail "deckwm did not start"
}

# wait_for_log PATTERN [tries]: poll the deckwm log for PATTERN.
wait_for_log() {
    tries=${2:-100}
    while [ "$tries" -gt 0 ]; do
        grep -q -- "$1" "$DECKWM_TEST_TMP/deckwm.log" 2>/dev/null && return 0
        kill -0 "$WM_PID" 2>/dev/null || return 1
        tries=$((tries - 1))
        sleep 0.05
    done
    return 1
}

# wait_until CMD...: retry a command for up to 5 seconds.
wait_until() {
    tries=100
    while [ "$tries" -gt 0 ]; do
        "$@" >/dev/null 2>&1 && return 0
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

CLIENT_N=0
# spawn_client NAME [testclient args...]: start a test client in the
# background. Sets NAME_WIN to its window id and NAME_PID to its pid; its
# stderr goes to $DECKWM_TEST_TMP/NAME.log.
spawn_client() {
    name=$1
    shift
    out="$DECKWM_TEST_TMP/$name.id"
    # A name used before leaves its file; the background job truncates it
    # only when it gets going, so don't read the stale one.
    rm -f "$out"
    "$DECKWM_TESTCLIENT" "$@" >"$out" 2>"$DECKWM_TEST_TMP/$name.log" &
    eval "${name}_PID=$!"
    tries=100
    while [ ! -s "$out" ] && [ "$tries" -gt 0 ]; do
        tries=$((tries - 1))
        sleep 0.05
    done
    [ -s "$out" ] || fail "test client $name did not start"
    eval "${name}_WIN=$(cat "$out")"
}

# win_geom WIN: print "X Y W H" of a window in root coordinates.
win_geom() {
    xwininfo -id "$1" | awk '
        /Absolute upper-left X/ { x = $NF }
        /Absolute upper-left Y/ { y = $NF }
        /Width:/ { w = $NF }
        /Height:/ { h = $NF }
        END { print x, y, w, h }'
}

# wa FIELD: the focused output's work area (x, y, w or h), i.e. the screen
# minus the bar and any docks.
wa() {
    n=$($DECKWM_MSG -n outputs get_outputs)
    i=0
    while [ "$i" -lt "$n" ]; do
        if [ "$($DECKWM_MSG -f outputs.$i.focused get_outputs)" = true ]; then
            $DECKWM_MSG -f "outputs.$i.workarea.$1" get_outputs
            return
        fi
        i=$((i + 1))
    done
}

# frame_of WIN: the window's parent (its deckwm frame).
frame_of() {
    xwininfo -tree -id "$1" | awk '/Parent window id:/ { print $4 }'
}

# win_mapped WIN: succeed if the window is viewable.
win_mapped() {
    xwininfo -id "$1" | grep -q 'Map State: IsViewable'
}

# expect_eq ACTUAL EXPECTED MESSAGE
expect_eq() {
    [ "$1" = "$2" ] || fail "$3: expected '$2', got '$1'"
}
