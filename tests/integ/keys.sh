# Key bindings run commands; reload picks up a changed config; bad
# config lines are reported with line numbers but don't stop the rest.
. "$DECKWM_TEST_LIB"

cfg="$DECKWM_TEST_TMP/config"
cat >"$cfg" <<EOF
set \$mod Mod4
bindsym \$mod+Return exec $DECKWM_TESTCLIENT --class launched-one
bindsym \$mod+Shift+q kill
bindsym \$mod+Hyper+x nop
EOF

start_wm -c "$cfg"
wait_for_log "$cfg:4: unknown modifier" || fail "config error not reported with line"
# The mistake shows the boot panel, which holds the keyboard until a click.
wait_until sh -c "[ \"\$($DECKWM_MSG -f boot.mode get_diag)\" = boot ]" ||
    fail "no boot panel for the config error"
xdotool mousemove 5 1000 click 1
wait_until sh -c "[ \"\$($DECKWM_MSG -f boot.mode get_diag)\" = hidden ]" ||
    fail "the boot panel did not close"

xdotool key super+Return
wait_until sh -c "$DECKWM_MSG get_tree | grep -q launched-one" ||
    fail "Super+Return did not launch the client"
expect_eq "$($DECKWM_MSG -f clients.0.focused get_tree)" true "launched client focused"

# Super+Shift+q closes the focused window politely.
xdotool key super+shift+q
wait_until sh -c "[ \"\$($DECKWM_MSG -n clients get_tree)\" = 0 ]" ||
    fail "kill binding did not close the window"

# Change the binding and reload.
sed -i 's/launched-one/launched-two/' "$cfg"
$DECKWM_MSG reload || fail "reload command failed"
wait_for_log "config reloaded" || fail "no reload log line"
xdotool key super+Return
wait_until sh -c "$DECKWM_MSG get_tree | grep -q launched-two" ||
    fail "reload did not pick up the new binding"

# Num Lock must not break bindings.
xdotool key Num_Lock
xdotool key super+shift+q
wait_until sh -c "[ \"\$($DECKWM_MSG -n clients get_tree)\" = 0 ]" ||
    fail "binding ignored with Num Lock on"
xdotool key Num_Lock

# IPC command errors come back to the caller.
status=0
$DECKWM_MSG -q "kill bogus" || status=$?
expect_eq "$status" 2 "bad kill argument"

# --check-config reports the bad line and fails; a good file passes.
out=$("$DECKWM" -c "$cfg" --check-config) && fail "--check-config accepted a bad file"
echo "$out" | grep -q "$cfg:4:" || fail "--check-config output: $out"
sed -i '/Hyper/d' "$cfg"
"$DECKWM" -c "$cfg" --check-config | grep -q "config ok :: 8x6 grid, 2 binds" ||
    fail "--check-config rejected a good file"

stop_wm
