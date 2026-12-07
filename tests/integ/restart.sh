# `restart` re-executes deckwm and keeps windows, layout, names and pins.
. "$DECKWM_TEST_LIB"

cmd() { $DECKWM_MSG -q "$@" || fail "command failed: $*"; }
# Frames are recreated on restart, so their ids are left out.
snapshot() {
    {
        $DECKWM_MSG get_grid
        $DECKWM_MSG get_tree
        cmd jack 5,3
        $DECKWM_MSG get_tree
        cmd jack 4,3
    } | sed 's/"frame":[0-9]*,//g' >"$1"
}

cfg="$DECKWM_TEST_TMP/config"
cat >"$cfg" <<EOF
exec $DECKWM_TESTCLIENT --class OnlyOnce
ice drop key Mod4+grave exec $DECKWM_TESTCLIENT --class Drop
EOF
start_wm -c "$cfg"
wait_until sh -c "$DECKWM_MSG get_tree | grep -q OnlyOnce" || fail "exec line did not run"

# Node 4,3: OnlyOnce | (A over B, tabbed) plus a floating E.
spawn_client a --class A
cmd split v
spawn_client b --class B
cmd layout tabbed
cmd resize grow width 10 ppt
spawn_client e --class E
cmd floating enable
# Node 5,3: D, named and pinned to 3.
cmd jack right
spawn_client d --class D
cmd name comms
cmd pin 3
# A scratchpad window and an open ICE panel.
spawn_client f --class F
cmd move scratchpad
cmd jack left
cmd ice drop
wait_until sh -c "$DECKWM_MSG get_tree | grep -q '\"ice\":\"drop\"'" || fail "ICE panel"
cmd ice drop   # dismiss: hidden but still owned
cmd focus left

snapshot "$DECKWM_TEST_TMP/before"
old_pid=$WM_PID

$DECKWM_MSG -q restart || true
wait_for_log "restart: restored" || fail "no restore log line"
# Same process (exec, not fork), still running.
kill -0 "$old_pid" || fail "deckwm died during restart"
wait_until $DECKWM_MSG -q get_version || fail "IPC not back after restart"
sleep 0.3

snapshot "$DECKWM_TEST_TMP/after"
if ! cmp -s "$DECKWM_TEST_TMP/before" "$DECKWM_TEST_TMP/after"; then
    echo "--- before"; cat "$DECKWM_TEST_TMP/before"
    echo "--- after"; cat "$DECKWM_TEST_TMP/after"
    fail "state changed across restart"
fi

# exec lines don't run again after a restart.
sleep 0.5
expect_eq "$($DECKWM_MSG get_tree | grep -o '"class":"OnlyOnce","instance"' | wc -l)" 1 \
    "exec line ran again after restart"

# Hidden windows stayed hidden through the restart.
win_mapped "$f_WIN" && fail "scratchpad window shown after restart"
win_mapped "$d_WIN" && fail "window on another node shown after restart"

# The scratchpad and the ICE panel still work.
cmd scratchpad show
win_mapped "$f_WIN" || fail "scratchpad lost"
cmd ice drop
sleep 0.2
$DECKWM_MSG get_tree | grep -q '"ice":"drop","scratchpad":false' || fail "ICE panel lost its window"
expect_eq "$($DECKWM_MSG get_tree | grep -o '"class":"Drop","instance"' | wc -l)" 1 \
    "ICE panel relaunched instead of reused"

pkill -f deckwm-testclient
stop_wm
