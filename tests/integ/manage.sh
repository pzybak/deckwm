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
expect_eq "$(win_geom "$(frame_of "$a_WIN")" | cut -d' ' -f2,4)" "8 1064" "managed frame geometry"
# The client sits inside the frame below the header (1px border, 22px header).
expect_eq "$(win_geom "$a_WIN" | cut -d' ' -f2,4)" "30 1041" "client inside frame"
xprop -id "$a_WIN" _NET_FRAME_EXTENTS | grep -q '= 1, 1, 22, 1' ||
    fail "_NET_FRAME_EXTENTS: $(xprop -id "$a_WIN" _NET_FRAME_EXTENTS)"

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
