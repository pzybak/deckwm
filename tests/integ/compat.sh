# ICCCM/EWMH behavior real applications depend on.
. "$DECKWM_TEST_LIB"

q() { $DECKWM_MSG -f "$1" get_tree; }
# client_field WIN FIELD: a field of the client with that window id.
client_field() {
    want=$(printf '%d' "$1")
    n=$($DECKWM_MSG -n clients get_tree)
    i=0
    while [ "$i" -lt "$n" ]; do
        if [ "$($DECKWM_MSG -f clients.$i.window get_tree)" = "$want" ]; then
            $DECKWM_MSG -f "clients.$i.$2" get_tree
            return
        fi
        i=$((i + 1))
    done
    echo "missing"
}
root_child() { [ "$(frame_of "$1")" = "$(xwininfo -root | awk '/Window id:/ { print $4 }')" ]; }

# deckwm's own bar is off here so dock struts can be checked alone.
printf 'bar position none\n' >"$DECKWM_TEST_TMP/cfg"
start_wm -c "$DECKWM_TEST_TMP/cfg"

# --- PID comes from XRes even without _NET_WM_PID.
spawn_client main --class Main --no-pid
wait_for_log "managed $main_WIN" || fail "main not managed"
expect_eq "$(client_field "$main_WIN" pid)" "$main_PID" "pid via XRes"

# --- A transient dialog floats, centered over its parent, and gets focus.
spawn_client dlg --class Dlg --size 300x200 --transient-for "$main_WIN"
wait_for_log "managed $dlg_WIN" || fail "dialog not managed"
expect_eq "$(client_field "$dlg_WIN" floating)" true "dialog floats"
expect_eq "$(client_field "$dlg_WIN" type)" dialog "transient typed as dialog"
expect_eq "$(client_field "$dlg_WIN" focused)" true "dialog focused"
read -r mx my mw mh <<EOF
$(win_geom "$(frame_of "$main_WIN")")
EOF
read -r dx dy dw dh <<EOF
$(win_geom "$(frame_of "$dlg_WIN")")
EOF
cx=$((dx + dw / 2 - (mx + mw / 2)))
cy=$((dy + dh / 2 - (my + mh / 2)))
[ "${cx#-}" -le 1 ] && [ "${cy#-}" -le 1 ] || fail "dialog not centered over parent ($cx,$cy)"
expect_eq "$(win_geom "$dlg_WIN" | cut -d' ' -f3,4)" "300 200" "dialog keeps its size"

# Closing the dialog returns focus to its parent.
kill "$dlg_PID"
wait_for_log "unmanaged $dlg_WIN" || fail "dialog not unmanaged"
wait_until sh -c "[ \"\$($DECKWM_MSG -f clients.0.focused get_tree)\" = true ]" ||
    fail "focus did not return to parent"

# --- Fixed-size windows and typed utility windows float.
spawn_client fixed --class Fixed --size 400x300 --min 400x300 --max 400x300
spawn_client util --class Util --type utility
wait_for_log "managed $util_WIN" || fail "utility not managed"
expect_eq "$(client_field "$fixed_WIN" floating)" true "fixed-size window floats"
expect_eq "$(client_field "$util_WIN" floating)" true "utility window floats"
kill "$fixed_PID" "$util_PID"

# --- Urgency: a background window's urgency hint shows up, focus clears it.
spawn_client other --class Other
spawn_client urg --class Urg --urgent
wait_for_log "managed $urg_WIN" || fail "urgent client not managed"
# It was focused on map, so the hint is cleared.
expect_eq "$(client_field "$urg_WIN" urgent)" false "focused window not urgent"
$DECKWM_MSG -q focus left
# _NET_WM_STATE_DEMANDS_ATTENTION from a pager-style request.
xdotool set_window --urgency 1 "$urg_WIN"
sleep 0.2
expect_eq "$(client_field "$urg_WIN" urgent)" true "urgency hint on unfocused window"
xprop -id "$urg_WIN" _NET_WM_STATE | grep -q DEMANDS_ATTENTION ||
    fail "_NET_WM_STATE lacks DEMANDS_ATTENTION"
$DECKWM_MSG -q focus right
expect_eq "$(client_field "$urg_WIN" urgent)" false "focus clears urgency"

# --- _NET_ACTIVE_WINDOW from a pager focuses the window.
"$DECKWM_TESTCLIENT" --send active "$other_WIN" 2
wait_until sh -c "xprop -root _NET_ACTIVE_WINDOW | grep -q $(printf '%#x' "$other_WIN")" ||
    fail "_NET_ACTIVE_WINDOW request ignored"

# --- _NET_WM_STATE fullscreen request.
"$DECKWM_TESTCLIENT" --send state "$other_WIN" add FULLSCREEN
sleep 0.2
expect_eq "$(win_geom "$other_WIN")" "0 0 1920 1080" "fullscreen via _NET_WM_STATE"
"$DECKWM_TESTCLIENT" --send state "$other_WIN" remove FULLSCREEN
sleep 0.2
[ "$(win_geom "$other_WIN")" != "0 0 1920 1080" ] || fail "fullscreen removal ignored"

# --- _NET_CLOSE_WINDOW closes politely.
spawn_client closeme --class CloseMe
"$DECKWM_TESTCLIENT" --send close "$closeme_WIN"
wait_for_log "unmanaged $closeme_WIN" || fail "_NET_CLOSE_WINDOW ignored"
grep -q delete "$DECKWM_TEST_TMP/closeme.log" || fail "close was not WM_DELETE_WINDOW"

# --- A window that starts fullscreen is fullscreen.
spawn_client fs --class Fs --fullscreen
wait_for_log "managed $fs_WIN" || fail "fullscreen client not managed"
expect_eq "$(win_geom "$fs_WIN")" "0 0 1920 1080" "initially fullscreen window"
kill "$fs_PID"

# --- A dock with a top strut shrinks the tiling area and stays unframed.
spawn_client dock --class Dock --type dock --size 1920x30 --strut 0,0,30,0
wait_for_log "managed $dock_WIN" || fail "dock not managed"
root_child "$dock_WIN" || fail "dock was reparented"
xprop -root _NET_WORKAREA | grep -q '= 0, 30, 1920, 1050' ||
    fail "workarea: $(xprop -root _NET_WORKAREA)"
fy=$(win_geom "$(frame_of "$main_WIN")" | cut -d' ' -f2)
expect_eq "$fy" 38 "tiled frame below the dock strut"
kill "$dock_PID"
wait_for_log "unmanaged $dock_WIN" || fail "dock not unmanaged"
wait_until sh -c "xprop -root _NET_WORKAREA | grep -q '= 0, 0, 1920, 1080'" ||
    fail "workarea not restored after dock exit"

# --- Clean exit gives windows back to the root.
stop_wm
root_child "$main_WIN" || fail "window still in a frame after exit"
win_mapped "$main_WIN" || fail "window unmapped after exit"

# --- A crash (SIGKILL) loses nothing: the save-set reparents windows.
start_wm -c "$DECKWM_TEST_TMP/cfg"
wait_for_log "managed $main_WIN" || fail "window not re-adopted"
kill -9 "$WM_PID"
wait "$WM_PID" 2>/dev/null
sleep 0.2
root_child "$main_WIN" || fail "window lost in a frame after crash"
win_mapped "$main_WIN" || fail "window unmapped after crash"

kill "$main_PID" "$other_PID" "$urg_PID" 2>/dev/null
exit 0
