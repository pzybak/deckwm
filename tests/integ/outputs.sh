# Multiple monitors share one grid: each shows its own node.
# Runs on a 2880x1080 screen split into two fake RandR monitors.
. "$DECKWM_TEST_LIB"

cmd() { $DECKWM_MSG -q "$@" || fail "command failed: $*"; }
o() { $DECKWM_MSG -f "$1" get_outputs; }
x_of() { win_geom "$(frame_of "$1")" | cut -d' ' -f1; }
mon() { "$DECKWM_TESTCLIENT" --send "$@" || fail "monitor change failed: $*"; }

# The bar is off so dock struts per output can be checked alone (bars on
# several outputs are covered in bar.sh).
printf 'bar position none\n' >"$DECKWM_TEST_TMP/cfg"
start_wm -c "$DECKWM_TEST_TMP/cfg"
mon monitor-add L 1920x1080+0+0 309x174      # 14" 1080p laptop panel
mon monitor-add R 960x1080+1920+0 254x286
wait_until sh -c "[ \"\$($DECKWM_MSG -n outputs get_outputs)\" = 2 ]" || fail "two outputs"

expect_eq "$(o outputs.0.name),$(o outputs.0.node)" "L,4,3" "laptop keeps the start node"
expect_eq "$(o outputs.1.name),$(o outputs.1.node)" "R,5,3" "right monitor gets the node to the right"
expect_eq "$(o outputs.0.scale)" 1.75 "scale from physical size (157 dpi)"
expect_eq "$(o outputs.1.scale)" 1 "scale for a 96 dpi monitor"

spawn_client a --class A
[ "$(x_of "$a_WIN")" -lt 1920 ] || fail "A not on the laptop panel"

# $mod+o style: focus the next output; new windows go to its node.
cmd jack output next
expect_eq "$(o outputs.1.focused)" true "focus moved to R"
spawn_client b --class B
[ "$(x_of "$b_WIN")" -ge 1920 ] || fail "B not on R"
win_mapped "$a_WIN" || fail "A hidden while R has focus"

# Focus crosses outputs at the edge of a node.
cmd focus left
expect_eq "$(o outputs.0.focused)" true "focus left crossed to L"
expect_eq "$($DECKWM_MSG -f clients.0.focused get_tree)" true "A focused"

# Jacking to a node shown on the other output focuses that output.
cmd jack 5,3
expect_eq "$(o outputs.1.focused)" true "jack to a visible node moves focus there"
expect_eq "$(o outputs.0.node)" "4,3" "the other output kept its node"

# Carry A over to R.
cmd jack output left
cmd carry output right
[ "$(x_of "$a_WIN")" -ge 1920 ] || fail "carry output did not move A to R"
expect_eq "$(o outputs.1.focused)" true "carry follows the window"

# A dock on R reserves space only on R.
spawn_client dock --class Dock --type dock --size 960x30 --pos 1920,0 \
    --strut-partial 0,0,30,0,0,0,0,0,1920,2879,0,0
sleep 0.3
expect_eq "$(o outputs.1.workarea.y),$(o outputs.0.workarea.y)" "30,0" "per-output struts"
kill "$dock_PID"

# Unplugging R keeps its node and windows; nothing is lost.
mon monitor-del R
wait_until sh -c "[ \"\$($DECKWM_MSG -n outputs get_outputs)\" = 1 ]" || fail "R not removed"
expect_eq "$(o outputs.0.focused)" true "focus falls back to L"
win_mapped "$a_WIN" && fail "windows of an unplugged output still shown"
expect_eq "$($DECKWM_MSG -n clients get_tree)" 2 "windows survive unplugging"
cmd jack 5,3
[ "$(x_of "$a_WIN")" -lt 1920 ] || fail "node from R not shown on L"
win_mapped "$b_WIN" || fail "B not shown on L"

# Plugging R back gives it a free node, not one already on screen.
mon monitor-add R 960x1080+1920+0 254x286
wait_until sh -c "[ \"\$($DECKWM_MSG -n outputs get_outputs)\" = 2 ]" || fail "R not re-added"
[ "$(o outputs.1.node)" != "5,3" ] || fail "R took the node shown on L"

kill "$a_PID" "$b_PID"
stop_wm
