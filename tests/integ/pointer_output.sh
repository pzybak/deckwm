# The focused output follows the pointer, also over the bare desktop, so
# the console, map and new windows open on the monitor in use.
# Runs on a 2880x1080 screen split into two fake RandR monitors.
. "$DECKWM_TEST_LIB"

cmd() { $DECKWM_MSG -q "$@" || fail "command failed: $*"; }
o() { $DECKWM_MSG -f "$1" get_outputs; }
x_of() { win_geom "$(frame_of "$1")" | cut -d' ' -f1; }
mon() { "$DECKWM_TESTCLIENT" --send "$@" || fail "monitor change failed: $*"; }
warp() { "$DECKWM_TESTCLIENT" --send warp "$1" "$2" || fail "warp failed"; sleep 0.2; }

printf 'bar position none\n' >"$DECKWM_TEST_TMP/cfg"
start_wm -c "$DECKWM_TEST_TMP/cfg"
mon monitor-add L 1920x1080+0+0 309x174
mon monitor-add R 960x1080+1920+0 254x286
wait_until sh -c "[ \"\$($DECKWM_MSG -n outputs get_outputs)\" = 2 ]" || fail "two outputs"

warp 500 500
spawn_client a --class A
expect_eq "$(o outputs.0.focused)" true "L focused to start"

# Onto R's empty desktop: R is focused, and a new window opens there.
warp 2400 500
expect_eq "$(o outputs.1.focused)" true "pointer on R's desktop focuses R"
spawn_client b --class B
[ "$(x_of "$b_WIN")" -ge 1920 ] || fail "B did not open on R"

# Back over A on L: L and A are focused.
ax=$(x_of "$a_WIN")
warp $((ax + 50)) 500
expect_eq "$(o outputs.0.focused)" true "pointer on a window on L focuses L"
expect_eq "$($DECKWM_MSG -f clients.0.focused get_tree)" true "A focused"

# The console opens on the output under the pointer, and stays there
# while the pointer wanders.
is_open() { [ "$($DECKWM_MSG -f console.open get_diag)" = true ]; }
warp 2400 900
expect_eq "$(o outputs.1.focused)" true "pointer over B focuses R"
cmd console
wait_until is_open || fail "console did not open"
[ "$($DECKWM_MSG -f console.rect.x get_diag)" -ge 1920 ] || fail "console not on R"
warp 500 900
expect_eq "$(o outputs.1.focused)" true "focus stays while the console is open"
cmd console
wait_until sh -c "! [ \"\$($DECKWM_MSG -f console.open get_diag)\" = true ]" ||
    fail "console did not close"
stop_wm

# Without focus following the mouse, moving does nothing.
printf 'bar position none\nfocus_follows_mouse no\n' >"$DECKWM_TEST_TMP/cfg"
start_wm -c "$DECKWM_TEST_TMP/cfg"
mon monitor-add L 1920x1080+0+0 309x174
mon monitor-add R 960x1080+1920+0 254x286
wait_until sh -c "[ \"\$($DECKWM_MSG -n outputs get_outputs)\" = 2 ]" || fail "two outputs"
warp 500 500
warp 2400 500
expect_eq "$(o outputs.0.focused)" true "no focus change without focus_follows_mouse"
stop_wm
