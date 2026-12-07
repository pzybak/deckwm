# deckwm adopts existing windows, manages new ones, and tracks them in
# _NET_CLIENT_LIST.
. "$DECKWM_TEST_LIB"

# A window mapped before the WM starts must be adopted.
spawn_client early --size 200x100
start_wm
wait_for_log "managed $early_WIN" || fail "existing window not adopted"

spawn_client a --size 300x200
wait_until win_mapped "$a_WIN" || fail "new window not mapped"
wait_for_log "managed $a_WIN" || fail "new window not managed"
# Tiled next to the adopted window, inside the 8px gap.
expect_eq "$(win_geom "$(frame_of "$a_WIN")" | cut -d' ' -f2,4)" \
    "$(($(wa y) + 8)) $(($(wa h) - 16))" "managed frame geometry"
[ "$(wa y)" -gt 0 ] || fail "the bar reserves no space"
# The client sits inside the frame exactly as _NET_FRAME_EXTENTS says
# (left, right, top = header, bottom = footer + border).
ext=$(xprop -id "$a_WIN" _NET_FRAME_EXTENTS | sed 's/.*= //; s/,//g')
read -r el er et eb <<EOF
$ext
EOF
read -r fx fy fw fh <<EOF
$(win_geom "$(frame_of "$a_WIN")")
EOF
read -r cx cy cw ch <<EOF
$(win_geom "$a_WIN")
EOF
expect_eq "$cx,$cy" "$((fx + el)),$((fy + et))" "client position matches frame extents"
expect_eq "$cw,$ch" "$((fw - el - er)),$((fh - et - eb))" "client size matches frame extents"
[ "$et" -gt "$el" ] || fail "no header in frame extents: $ext"

xprop -root _NET_CLIENT_LIST | grep -q "$(printf '%#x' "$a_WIN")" ||
    fail "_NET_CLIENT_LIST missing new window"
xprop -root _NET_SUPPORTING_WM_CHECK | grep -q 'window id' ||
    fail "_NET_SUPPORTING_WM_CHECK not set"

# A window that unmaps itself is withdrawn.
spawn_client b --unmap-after 300
wait_for_log "unmanaged $b_WIN" || fail "withdrawn window still managed"

# A client that dies is forgotten (X sends UnmapNotify before
# DestroyNotify, so either may be the one that unmanages it).
kill "$a_PID"
wait_for_log "unmanaged $a_WIN" || fail "dead client still managed"
wait_until sh -c "! xprop -root _NET_CLIENT_LIST | grep -q $(printf '%#x' "$a_WIN")" ||
    fail "_NET_CLIENT_LIST still lists dead client"

kill "$early_PID" "$b_PID" 2>/dev/null
stop_wm
