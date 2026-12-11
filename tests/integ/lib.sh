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
    # Empty the log first: the redirection below only truncates once the
    # background job runs, and until then wait_for_log would find the
    # last deckwm's "started" and return before this one is up.
    : >"$DECKWM_TEST_TMP/deckwm.log"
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

# comp_diag FIELD: one field of get_diag's compositor part.
comp_diag() {
    $DECKWM_MSG -f "compositor.$1" get_diag
}

# comp_idle: wait (up to 10 s) until no frame has been drawn for 0.5 s.
comp_idle() {
    _ci_last=$(comp_diag frames)
    _ci_still=0
    tries=200
    while [ "$_ci_still" -lt 10 ] && [ "$tries" -gt 0 ]; do
        sleep 0.05
        _ci_now=$(comp_diag frames)
        if [ "$_ci_now" = "$_ci_last" ]; then
            _ci_still=$((_ci_still + 1))
        else
            _ci_still=0
            _ci_last=$_ci_now
        fi
        tries=$((tries - 1))
    done
    [ "$_ci_still" -ge 10 ]
}

# screen_matches_redraw MESSAGE [CMD...]: the screen as partial frames left
# it must be exactly what a whole redraw gives. `screenshot` draws one
# whole frame and also shows it, which repairs the screen, so a try counts
# only when that frame was the only one, was whole, and nothing asked for
# another meanwhile; a difference then fails at once. After a try that
# doesn't count, CMD (or time, without one) must bring new partial frames,
# and only partial ones, before the next try.
screen_matches_redraw() {
    _sm_msg=$1
    shift
    _sm_try=0
    while [ "$_sm_try" -lt 5 ]; do
        _sm_try=$((_sm_try + 1))
        comp_idle || fail "$_sm_msg: the screen never settled"
        _sm_by0=$(comp_diag redraws.by)
        _sm_p0=$(comp_diag redraws.partial)
        _sm_f0=$(comp_diag frames)
        "$DECKWM_TESTCLIENT" --grab-root "$DECKWM_TEST_TMP/screen.ppm" ||
            fail "$_sm_msg: cannot grab the screen"
        $DECKWM_MSG -q screenshot "$DECKWM_TEST_TMP/whole.ppm" ||
            fail "$_sm_msg: screenshot failed"
        _sm_f1=$(comp_diag frames)
        _sm_p1=$(comp_diag redraws.partial)
        _sm_by1=$(comp_diag redraws.by)
        if [ "$_sm_f1" -eq $((_sm_f0 + 1)) ] && [ "$_sm_p1" = "$_sm_p0" ] &&
            [ "$_sm_by1" = "$_sm_by0" ]; then
            cmp -s "$DECKWM_TEST_TMP/screen.ppm" "$DECKWM_TEST_TMP/whole.ppm" && return 0
            [ -n "${DECKWM_TEST_KEEP:-}" ] &&
                cp "$DECKWM_TEST_TMP/screen.ppm" "$DECKWM_TEST_TMP/whole.ppm" "$DECKWM_TEST_KEEP"
            fail "$_sm_msg: the screen differs from a whole redraw (try $_sm_try)"
        fi
        echo "$_sm_msg: try $_sm_try inconclusive (frames $_sm_f0 -> $_sm_f1," \
            "partial $_sm_p0 -> $_sm_p1)" >&2
        # The screen is repaired now: bring it a partial state again.
        _sm_fresh=0
        while [ "$_sm_fresh" = 0 ] && [ "$_sm_try" -lt 5 ]; do
            comp_idle || fail "$_sm_msg: the screen never settled"
            _sm_fb=$(comp_diag frames)
            _sm_pb=$(comp_diag redraws.partial)
            [ $# -gt 0 ] && "$@"
            tries=200
            while [ "$(comp_diag redraws.partial)" = "$_sm_pb" ] && [ "$tries" -gt 0 ]; do
                sleep 0.05
                tries=$((tries - 1))
            done
            comp_idle || fail "$_sm_msg: the screen never settled"
            _sm_df=$(($(comp_diag frames) - _sm_fb))
            _sm_dp=$(($(comp_diag redraws.partial) - _sm_pb))
            if [ "$_sm_dp" -gt 0 ] && [ "$_sm_df" -eq "$_sm_dp" ]; then
                _sm_fresh=1
            else
                _sm_try=$((_sm_try + 1))
            fi
        done
    done
    fail "$_sm_msg: no conclusive comparison in 5 tries"
}
