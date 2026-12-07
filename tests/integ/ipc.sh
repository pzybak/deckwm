# deckwm-msg can reach deckwm and read its state.
. "$DECKWM_TEST_LIB"

start_wm
sock="$XDG_RUNTIME_DIR/deckwm/ipc-$DISPLAY"
[ -S "$sock" ] || fail "socket $sock missing"
perms=$(stat -c %a "$sock")
expect_eq "$perms" 600 "socket permissions"
expect_eq "$(stat -c %a "$XDG_RUNTIME_DIR/deckwm")" 700 "socket dir permissions"

expect_eq "$($DECKWM_MSG -f version get_version)" "$($DECKWM --version | cut -d' ' -f2)" "version"
expect_eq "$($DECKWM_MSG -n clients get_tree)" 0 "empty tree"

spawn_client a
wait_for_log "managed $a_WIN" || fail "client not managed"
expect_eq "$($DECKWM_MSG -n clients get_tree)" 1 "one client"
expect_eq "$(printf '0x%08x' "$($DECKWM_MSG -f clients.0.window get_tree)")" "$a_WIN" "client window id"

$DECKWM_MSG -q nop || fail "nop command failed"
status=0
$DECKWM_MSG -q definitely-not-a-command || status=$?
expect_eq "$status" 2 "unknown command exit status"

# Garbage on the socket must not take deckwm down.
printf 'garbage garbage garbage' | timeout 2 nc -N -U "$sock" >/dev/null 2>&1 || true
# A header claiming an oversized payload must be rejected, not buffered.
printf 'DKWM\377\377\377\177\000\000\000\000' | timeout 2 nc -N -U "$sock" >/dev/null 2>&1 || true
$DECKWM_MSG -q get_version || fail "deckwm unresponsive after bad client"

kill "$a_PID"
stop_wm
[ ! -e "$sock" ] || fail "socket not removed on exit"
