# Floating toggle, mouse drag, scratchpad, and ICE panels.
. "$DECKWM_TEST_LIB"

cmd() { $DECKWM_MSG -q "$@" || fail "command failed: $*"; }
# field_of CLASS FIELD
field_of() {
    n=$($DECKWM_MSG -n clients get_tree)
    i=0
    while [ "$i" -lt "$n" ]; do
        if [ "$($DECKWM_MSG -f clients.$i.class get_tree)" = "$1" ]; then
            $DECKWM_MSG -f "clients.$i.$2" get_tree
            return
        fi
        i=$((i + 1))
    done
    echo missing
}
win_of() { printf '0x%08x' "$(field_of "$1" window)"; }

cfg="$DECKWM_TEST_TMP/config"
cat >"$cfg" <<EOF
set \$mod Mod4
floating_modifier \$mod
ice drop key \$mod+grave size 100%x40% position top exec $DECKWM_TESTCLIENT --class IceDrop
ice calc key \$mod+c class IceCalc size 400x300 position center exec $DECKWM_TESTCLIENT --class IceCalc
EOF
start_wm -c "$cfg"

# --- Floating toggle keeps the window where it was.
spawn_client a --class A
spawn_client b --class B
cmd floating toggle
expect_eq "$(field_of B floating)" true "floating toggle"
expect_eq "$($DECKWM_MSG -n tree.children get_tree)" 1 "floated window left the tree"

# --- Modifier + drag moves the floating window.
fb=$(frame_of "$b_WIN")
read -r x0 y0 w0 h0 <<EOF
$(win_geom "$fb")
EOF
xdotool mousemove $((x0 + 50)) $((y0 + 50))
xdotool keydown super mousedown 1
xdotool mousemove $((x0 + 150)) $((y0 + 110))
xdotool mouseup 1 keyup super
sleep 0.2
read -r x1 y1 w1 h1 <<EOF
$(win_geom "$fb")
EOF
expect_eq "$((x1 - x0)),$((y1 - y0))" "100,60" "drag moved the window"
expect_eq "$w1x$h1" "$w0x$h0" "drag kept the size"

# Right button resizes from the nearest corner (top-left here; the
# bottom-right is past the screen edge after the move).
xdotool mousemove $((x1 + 30)) $((y1 + 30))
xdotool keydown super mousedown 3
xdotool mousemove $((x1 - 20)) $((y1 + 0))
xdotool mouseup 3 keyup super
sleep 0.2
read -r x2 y2 w2 h2 <<EOF
$(win_geom "$fb")
EOF
expect_eq "$((w2 - w1)),$((x1 - x2))" "50,50" "drag resized from the left edge"
expect_eq "$((h2 - h1))" 30 "drag resized from the top edge"

cmd floating toggle
expect_eq "$(field_of B floating)" false "back to tiled"

# --- Scratchpad hides and recalls a window.
cmd move scratchpad
expect_eq "$(field_of B scratchpad)" true "in the scratchpad"
win_mapped "$b_WIN" && fail "scratchpad window still shown"
cmd jack right
cmd scratchpad show
win_mapped "$b_WIN" || fail "scratchpad show did not bring it back"
expect_eq "$(field_of B node)" "5,3" "scratchpad window shown on the current node"
cmd scratchpad show
win_mapped "$b_WIN" && fail "second scratchpad show did not hide it"
cmd jack left

# --- ICE: the first summon launches and captures the window.
xdotool key super+grave
wait_until sh -c "$DECKWM_MSG get_tree | grep -q IceDrop" || fail "ICE panel not launched"
drop=$(win_of IceDrop)
expect_eq "$(field_of IceDrop ice)" drop "window captured as ICE panel"
expect_eq "$(field_of IceDrop focused)" true "ICE panel focused"
sleep 0.3   # slide-in animation
# Top panel: full width inside the gap, 40% of the height, at the top.
read -r ix iy iw ih <<EOF
$(win_geom "$(frame_of "$drop")")
EOF
expect_eq "$ix,$iy" "8,$(($(wa y) + 8))" "ICE panel position"
expect_eq "$iw" 1904 "ICE panel width"
expect_eq "$ih" $(( ($(wa h) - 16) * 40 / 100 )) "ICE panel height"

# Pressing the key again dismisses it.
xdotool key super+grave
sleep 0.1
win_mapped "$drop" && fail "ICE panel not dismissed"
# It isn't part of any node, so the node grid didn't change.
expect_eq "$($DECKWM_MSG -n nodes get_grid)" 1 "ICE panel did not create a node"

# It follows you to another node.
cmd jack right
xdotool key super+grave
sleep 0.3
win_mapped "$drop" || fail "ICE panel not shown on the new node"
expect_eq "$(field_of IceDrop focused)" true "ICE panel focused on the new node"
# Leaving the panel open while traveling keeps it on screen.
cmd jack left
win_mapped "$drop" || fail "open ICE panel hidden after travel"

# Closing the app and summoning again relaunches it.
cmd kill
wait_until sh -c "! $DECKWM_MSG get_tree | grep -q IceDrop" || fail "ICE app did not close"
xdotool key super+grave
wait_until sh -c "$DECKWM_MSG get_tree | grep -q IceDrop" || fail "ICE panel not relaunched"

# A class-matched panel ignores windows of that class it didn't launch.
spawn_client stray --class IceCalc
expect_eq "$(field_of IceCalc ice)" null "unrelated window not captured"
kill "$stray_PID"
cmd ice calc
wait_until sh -c "[ \"\$($DECKWM_MSG get_tree | grep -o '\"ice\":\"calc\"')\" != '' ]" ||
    fail "class-matched panel not captured"

status=0
$DECKWM_MSG -q ice nope || status=$?
expect_eq "$status" 2 "unknown panel rejected"

pkill -f "deckwm-testclient --class Ice" 2>/dev/null
kill "$a_PID" "$b_PID" 2>/dev/null
stop_wm
