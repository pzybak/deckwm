# Tiling inside a node: splits, focus, move, tabbed, fullscreen, resize.
. "$DECKWM_TEST_LIB"

q() { $DECKWM_MSG -f "$1" get_tree; }
cmd() { $DECKWM_MSG -q "$@" || fail "command failed: $*"; }
x_of() { win_geom "$1" | cut -d' ' -f1; }
y_of() { win_geom "$1" | cut -d' ' -f2; }

src_cfg="$(dirname "$DECKWM_TEST_LIB")/../../data/config"
start_wm -c "$src_cfg"
spawn_client a --class A
spawn_client b --class B
spawn_client c --class C
wait_until sh -c "[ \"\$($DECKWM_MSG -n clients get_tree)\" = 3 ]" || fail "3 clients"

expect_eq "$(q tree.layout)" splith "workspace layout"
expect_eq "$(q tree.children.0.class),$(q tree.children.1.class),$(q tree.children.2.class)" \
    "A,B,C" "insertion order"
# Gaps: 8px at the edges and between frames.
fa=$(frame_of "$a_WIN")
fb=$(frame_of "$b_WIN")
expect_eq "$(win_geom "$fa" | cut -d' ' -f1,2)" "8 $(($(wa y) + 8))" "first frame offset"
gap=$(( $(x_of "$fb") - $(x_of "$fa") - $(win_geom "$fa" | cut -d' ' -f3) ))
expect_eq "$gap" 8 "gap between frames"

# Focus moves left; the newest window started focused.
expect_eq "$(q tree.children.2.selected)" true "C focused at start"
xdotool key super+h
wait_until sh -c "[ \"\$($DECKWM_MSG -f tree.children.1.selected get_tree)\" = true ]" ||
    fail "Super+h did not focus B"

# Move B left past A.
xdotool key super+shift+h
wait_until sh -c "[ \"\$($DECKWM_MSG -f tree.children.0.class get_tree)\" = B ]" ||
    fail "Super+Shift+h did not move B left"
[ "$(x_of "$b_WIN")" -lt "$(x_of "$a_WIN")" ] || fail "B not left of A on screen"

# Split vertically and open D below B.
cmd split v
spawn_client d --class D
wait_until sh -c "[ \"\$($DECKWM_MSG -f tree.children.0.layout get_tree)\" = splitv ]" ||
    fail "split v did not make a vertical container"
expect_eq "$(q tree.children.0.children.1.class)" D "D below B"
expect_eq "$(x_of "$d_WIN")" "$(x_of "$b_WIN")" "D aligned with B"
[ "$(y_of "$d_WIN")" -gt "$(y_of "$b_WIN")" ] || fail "D not below B"

# Closing D collapses the container again.
cmd kill
wait_until sh -c "[ \"\$($DECKWM_MSG -f tree.children.0.type get_tree)\" = window ]" ||
    fail "single-child container not collapsed"

# Tabbed: only the focused window is shown.
cmd layout tabbed
win_mapped "$b_WIN" || fail "focused tab hidden"
win_mapped "$a_WIN" && fail "background tab still shown"
xprop -id "$a_WIN" WM_STATE | grep -q Iconic || fail "hidden tab not Iconic"
cmd focus right
win_mapped "$a_WIN" || fail "focus right did not switch tabs"
win_mapped "$b_WIN" && fail "previous tab still shown"
cmd layout toggle split
win_mapped "$b_WIN" || fail "toggle split did not restore B"
xprop -id "$b_WIN" WM_STATE | grep -q Normal || fail "shown window not Normal"

# Fullscreen covers the whole screen and sets _NET_WM_STATE.
cmd fullscreen
expect_eq "$(win_geom "$a_WIN")" "0 0 1920 1080" "fullscreen geometry"
xprop -id "$a_WIN" _NET_WM_STATE | grep -q FULLSCREEN || fail "_NET_WM_STATE not set"
cmd fullscreen
[ "$(win_geom "$a_WIN")" != "0 0 1920 1080" ] || fail "fullscreen not undone"
xprop -id "$a_WIN" _NET_WM_STATE | grep -q FULLSCREEN && fail "_NET_WM_STATE not cleared"

# Resize grows the focused window.
before=$(win_geom "$a_WIN" | cut -d' ' -f3)
cmd resize grow width 10 ppt
after=$(win_geom "$a_WIN" | cut -d' ' -f3)
[ "$after" -gt "$before" ] || fail "resize grow did nothing ($before -> $after)"

# Bad arguments are rejected.
status=0
$DECKWM_MSG -q layout sideways || status=$?
expect_eq "$status" 2 "bad layout rejected"

kill "$a_PID" "$b_PID" "$c_PID"
stop_wm
