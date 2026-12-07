# The matrix grid: travel, carrying windows, numbering, pins, names,
# EWMH desktops.
. "$DECKWM_TEST_LIB"

g() { $DECKWM_MSG -f "$1" get_grid; }
cmd() { $DECKWM_MSG -q "$@" || fail "command failed: $*"; }

src_cfg="$(dirname "$DECKWM_TEST_LIB")/../../data/config"
start_wm -c "$src_cfg"

# Start in the middle of the 8x6 grid, with key 1.
expect_eq "$(g current.coords)" "4,3" "start node"
expect_eq "$(g current.slot)" 1 "start node number"

spawn_client a --class A
wait_for_log "managed $a_WIN" || fail "A not managed"

# Super+Right jacks in to a new, empty node; A is hidden.
xdotool key super+Right
wait_until sh -c "[ \"\$($DECKWM_MSG -f current.coords get_grid)\" = 5,3 ]" ||
    fail "Super+Right did not move to 5,3"
win_mapped "$a_WIN" && fail "A still shown on another node"
expect_eq "$(g current.slot)" 2 "new node gets the next number"

# Super+1 goes back.
xdotool key super+1
wait_until sh -c "[ \"\$($DECKWM_MSG -f current.coords get_grid)\" = 4,3 ]" ||
    fail "Super+1 did not return to 4,3"
win_mapped "$a_WIN" || fail "A not shown again"
# The empty node 5,3 stopped existing and freed number 2.
expect_eq "$($DECKWM_MSG -n nodes get_grid)" 1 "empty node collected"

# Super+Shift+Right carries A to 5,3 and follows it.
xdotool key super+shift+Right
wait_until sh -c "[ \"\$($DECKWM_MSG -f current.coords get_grid)\" = 5,3 ]" ||
    fail "carry did not follow the window"
win_mapped "$a_WIN" || fail "carried window hidden"
expect_eq "$($DECKWM_MSG -f clients.0.focused get_tree)" true "carried window focused"
# 4,3 is empty but still exists? No: it is neither shown nor holding windows.
expect_eq "$($DECKWM_MSG -n nodes get_grid)" 1 "old node gone after carry"
expect_eq "$(g current.slot)" 2 "5,3 took the next number"

# Pin key 1 to an empty node elsewhere; it survives while empty.
cmd pin 1 1,1
cmd jack 1
expect_eq "$(g current.coords)" "1,1" "jack to pinned node"
cmd jack 5,3
expect_eq "$(g current.coords)" "5,3" "jack by coordinates"
cmd jack 1
expect_eq "$(g current.coords)" "1,1" "pinned empty node still there"
cmd unpin
cmd jack 5,3
status=0
$DECKWM_MSG -q jack 1 || status=$?
expect_eq "$(g current.coords)" "5,3" "released key leads nowhere"

# Names show in EWMH desktop names.
cmd name comms
xprop -root _NET_DESKTOP_NAMES | grep -q '"comms"' ||
    fail "desktop names: $(xprop -root _NET_DESKTOP_NAMES)"
expect_eq "$(g current.label)" comms "node label"
xprop -id "$a_WIN" _NET_WM_DESKTOP | grep -q '= 0' || fail "_NET_WM_DESKTOP"

# The grid edge stops travel.
cmd jack 8,6
cmd jack right
expect_eq "$(g current.coords)" "8,6" "edge of the grid"
status=0
$DECKWM_MSG -q jack 9,1 || status=$?
expect_eq "$status" 2 "coordinates outside the cap rejected"

kill "$a_PID"
stop_wm
