# Notifications: the D-Bus service, cards, timeouts, clicks and buttons,
# hovering, replacing, do-not-disturb, the history, and fullscreen.
. "$DECKWM_TEST_LIB"

n() { $DECKWM_MSG -f "notifications.$1" get_diag; }
cmd() {
    $DECKWM_MSG "$@" >/dev/null 2>"$DECKWM_TEST_TMP/cmd.err" ||
        fail "command failed: $* ($(cat "$DECKWM_TEST_TMP/cmd.err"))"
}
count() { $DECKWM_MSG -n notifications.shown get_diag; }
shown_is() { wait_until sh -c "[ \"\$($DECKWM_MSG -n notifications.shown get_diag)\" = $1 ]"; }
# hit N: the middle of hits.N
hit() { echo "$(( $(n "hits.$1.x") + $(n "hits.$1.w") / 2 )) $(( $(n "hits.$1.y") + $(n "hits.$1.h") / 2 ))"; }
send() { $DECKWM_NOTIFY "$@"; }
waiter() { out=$1; shift; $DECKWM_NOTIFY "$@" --wait >"$DECKWM_TEST_TMP/$out" & }
answer() { wait_until sh -c "[ \$(wc -l <\"$DECKWM_TEST_TMP/$1\") -ge 2 ]" && sed -n 2p "$DECKWM_TEST_TMP/$1"; }

# A private session bus.
dbus-daemon --session --fork --print-address=3 --print-pid=4 \
    3>"$DECKWM_TEST_TMP/bus.addr" 4>"$DECKWM_TEST_TMP/bus.pid"
DBUS_SESSION_BUS_ADDRESS=$(cat "$DECKWM_TEST_TMP/bus.addr")
export DBUS_SESSION_BUS_ADDRESS
trap 'kill $(cat "$DECKWM_TEST_TMP/bus.pid") 2>/dev/null' EXIT

printf 'effects no\nbindsym Mod4+n notify dismiss\n' >"$DECKWM_TEST_TMP/cfg"
start_wm -c "$DECKWM_TEST_TMP/cfg"
wait_for_log "notifications: serving" || fail "not serving notifications"
expect_eq "$(n serving)" true "owns org.freedesktop.Notifications"
send --caps | grep -qx actions || fail "no actions capability"
send --caps | grep -qx body-markup || fail "no body-markup capability"
send --info | grep -q "^deckwm deckwm .* 1.2$" || fail "server info: $(send --info)"

# A card: markup becomes plain text; it shows, then times out.
waiter t1 --app signal --summary Molly --body "<b>job</b> is on &amp; on" --timeout 800
wait_until sh -c "[ \"\$($DECKWM_MSG -n notifications.shown get_diag)\" = 1 ]" || fail "no card"
expect_eq "$(n shown.0.body)" "job is on & on" "markup removed"
expect_eq "$(n shown.0.app)" signal "app name"
expect_eq "$(answer t1)" "closed 1" "expired"
expect_eq "$(count)" 0 "gone after its timeout"
# Issue #7: redraws asked for by notifyd.c. A card that stays asks for
# none while nothing changes; a counting one about once a second.
asks() {
    v=$($DECKWM_MSG -f compositor.redraws.by get_diag |
        sed -n 's/.*"notifyd\.c": *\([0-9]*\).*/\1/p')
    echo "${v:-0}"
}
send --summary "stays put" --timeout 0 >/dev/null
shown_is 1 || fail "no card that stays"
sleep 0.3
a0=$(asks)
sleep 1.5
a1=$(asks)
expect_eq "$a1" "$a0" "no redraws for a card that stays"
cmd notify dismiss-all
shown_is 0
send --summary "counting" --timeout 4000 >/dev/null
shown_is 1 || fail "no counting card"
a0=$(asks)
sleep 2
a1=$(asks)
[ $((a1 - a0)) -ge 1 ] && [ $((a1 - a0)) -le 4 ] ||
    fail "a counting card asked for $((a1 - a0)) redraws in 2 s (want 1-4)"
cmd notify dismiss-all
shown_is 0

# Clicking the card runs its default action.
waiter t2 --summary "open me" --action default:Open --timeout 0
shown_is 1 || fail "no card to click"
sleep 0.2
read -r x y <<EOF
$(hit 0)
EOF
xdotool mousemove "$x" "$y" click 1
expect_eq "$(answer t2)" "action default" "default action on click"
shown_is 0 || fail "card stayed after its action"

# A button runs its own action.
waiter t3 --summary "reply?" --action default:Open --action reply:Reply --action read:Read \
    --timeout 0
shown_is 1
sleep 0.2
expect_eq "$(n hits.1.action)" 1 "first button is the second action (default is the card)"
read -r x y <<EOF
$(hit 1)
EOF
xdotool mousemove "$x" "$y" click 1
expect_eq "$(answer t3)" "action reply" "button action"
shown_is 0

# Right-click dismisses; CloseNotification closes.
waiter t4 --summary "right click" --timeout 0
shown_is 1
sleep 0.2
read -r x y <<EOF
$(hit 0)
EOF
xdotool mousemove "$x" "$y" click 3
expect_eq "$(answer t4)" "closed 2" "dismissed"
waiter t5 --summary "closed by the app" --timeout 0
shown_is 1
id=$(n shown.0.id)
send --close "$id"
expect_eq "$(answer t5)" "closed 3" "closed by call"

# Hovering holds the countdown.
send --summary "hold me" --timeout 1500 >/dev/null
shown_is 1
sleep 0.2
read -r x y <<EOF
$(hit 0)
EOF
xdotool mousemove "$x" "$y"
sleep 0.1
xdotool mousemove $((x + 3)) "$y"
sleep 2
expect_eq "$(count)" 1 "still there while hovered"
expect_eq "$(n shown.0.paused)" true "paused"
xdotool mousemove 5 1000
shown_is 0 || fail "did not go after the pointer left"

# Replacing keeps one card and the id.
first=$(send --summary "download" --progress 10 --timeout 0)
second=$(send --summary "download" --progress 70 --replaces "$first" --timeout 0)
expect_eq "$second" "$first" "same id"
expect_eq "$(count)" 1 "one card"
expect_eq "$(n shown.0.progress)" 70 "updated"
# More than three: the stack shows three; Super+n dismisses the newest.
send --summary two --timeout 0 >/dev/null
send --summary three --timeout 0 >/dev/null
send --summary four --timeout 0 >/dev/null
shown_is 4
expect_eq "$(n shown.0.summary)" four "newest first"
xdotool key super+n
shown_is 3 || fail "Super+n did not dismiss"
expect_eq "$(n shown.0.summary)" three "the newest went"
cmd notify dismiss-all
shown_is 0 || fail "dismiss-all"

# Do-not-disturb: held back and counted; critical still shows.
cmd notify dnd on
send --summary quiet >/dev/null
sleep 0.2
expect_eq "$(count)" 0 "held back"
expect_eq "$(n missed)" 1 "counted"
send --summary "battery 5%" --urgency 2 >/dev/null
shown_is 1 || fail "critical did not show"
expect_eq "$(n shown.0.urgency)" critical "critical"
expect_eq "$(n shown.0.left_ms)" -1 "critical stays"
cmd notify dismiss-all
cmd notify dnd off
# The history: in the console, and looking clears the count.
cmd notifications
wait_until sh -c "[ \"\$($DECKWM_MSG -f console.open get_diag)\" = true ]" || fail "no history"
[ "$($DECKWM_MSG -f console.total get_diag)" -ge 10 ] || fail "history too short"
expect_eq "$(n missed)" 0 "seen"
xdotool key Escape

# Fullscreen: ordinary ones wait, critical ones bring compositing back.
spawn_client fs --class Game --fullscreen
wait_until sh -c "[ \"\$($DECKWM_MSG -f compositor.redirected get_diag)\" = false ]" ||
    fail "fullscreen not unredirected"
send --summary "while gaming" >/dev/null
sleep 0.2
expect_eq "$(count)" 0 "held back over fullscreen"
expect_eq "$(n missed)" 1 "counted"
send --summary "overheating" --urgency 2 >/dev/null
wait_until sh -c "[ \"\$($DECKWM_MSG -f compositor.redirected get_diag)\" = true ]" ||
    fail "critical did not bring compositing back"
cmd notify dismiss-all
wait_until sh -c "[ \"\$($DECKWM_MSG -f compositor.redirected get_diag)\" = false ]" ||
    fail "compositing did not step aside again"
kill "$fs_PID"
stop_wm
