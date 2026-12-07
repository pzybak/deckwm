# The grid map: the overview's keys and clicks, and the map window that
# tiles like any other window.
. "$DECKWM_TEST_LIB"

mp() { $DECKWM_MSG -f "map.$1" get_diag; }
cur() { $DECKWM_MSG -f current.coords get_grid; }
cmd() {
    $DECKWM_MSG "$@" >/dev/null 2>"$DECKWM_TEST_TMP/cmd.err" ||
        fail "command failed: $* ($(cat "$DECKWM_TEST_TMP/cmd.err"))"
}
is_open() { [ "$($DECKWM_MSG -f map.open get_diag)" = true ]; }
open_map() { cmd map; wait_until is_open || fail "map did not open"; }
closed() { wait_until sh -c "! [ \"\$($DECKWM_MSG -f map.open get_diag)\" = true ]"; }
at() { wait_until sh -c "[ \"\$($DECKWM_MSG -f current.coords get_grid)\" = $1 ]" || fail "$2: at $(cur), want $1"; }
key() { xdotool key "$@"; sleep 0.1; }
# cell KIND COORDS: "x y" of the middle of a node's cell.
cell() {
    $DECKWM_MSG get_diag | python3 -c '
import json, sys
d = json.load(sys.stdin)["map"][sys.argv[1]]
c = [c for c in d if c["coords"] == sys.argv[2]][0]
print(c["x"] + c["w"] // 2, c["y"] + c["h"] // 2)' "$1" "$2"
}
shot="$DECKWM_TEST_TMP/shot.ppm"
pixel() { "$DECKWM_TESTCLIENT" --pixel "$shot" "$1" "$2"; }

printf 'effects no\nbindsym Mod4+g map\n' >"$DECKWM_TEST_TMP/cfg"
start_wm -c "$DECKWM_TEST_TMP/cfg"
spawn_client a --class A
cmd jack right
spawn_client b --class B
cmd jack left
sleep 0.2

# Opens on the current node; arrows move; Enter jacks in.
open_map
expect_eq "$(mp cursor)" 4,3 "cursor starts on the current node"
sleep 0.2
# Counts stay right however often the map redraws.
expect_eq "$(mp live)" 2 "live nodes"
expect_eq "$(mp windows)" 2 "windows"
key Right
expect_eq "$(mp cursor)" 5,3 "Right moves the cursor"
key Return
closed || fail "Enter did not close the map"
at 5,3 "Enter"
# An empty spot: Enter makes a node there.
open_map
key l
key Return
at 6,3 "Enter on an empty spot"
# Number keys go to nodes by number.
open_map
key 1
at 4,3 "1 in the map"
# Ctrl+N pins N to the node under the cursor and the map stays.
open_map
key Right
key ctrl+9
is_open || fail "the map closed after pinning"
expect_eq "$($DECKWM_MSG get_grid | python3 -c 'import json,sys; print([n["coords"] for n in json.load(sys.stdin)["nodes"] if n["slot"] == 9 and n["pinned"]])')" \
    "['5,3']" "Ctrl+9 pinned 9 to 5,3"
key Escape
closed || fail "Escape did not close"
# Shift+Enter carries the focused window.
open_map
key Down
key shift+Return
at 4,4 "Shift+Enter follows the window"
expect_eq "$($DECKWM_MSG get_tree | python3 -c 'import json,sys; print([c["node"] for c in json.load(sys.stdin)["clients"] if c["class"] == "A"][0])')" \
    4,4 "A carried to 4,4"
# n names the node under the cursor, through the console.
open_map
key Up
key n
wait_until sh -c "[ \"\$($DECKWM_MSG -f console.open get_diag)\" = true ]" || fail "n did not open the console"
expect_eq "$($DECKWM_MSG -f console.input get_diag)" ":name --node 4,3 " "console prefilled"
xdotool type --delay 15 home
key Return
expect_eq "$($DECKWM_MSG get_grid | python3 -c 'import json,sys; print([n["name"] for n in json.load(sys.stdin)["nodes"] if n["coords"] == "4,3"][0])')" \
    home "4,3 named"
at 4,4 "naming another node doesn't move you"
# A click on a cell jacks in; Super+g toggles.
open_map
read -r x y <<EOF
$(cell cells 5,3)
EOF
xdotool mousemove "$x" "$y" click 1
closed || fail "click did not close the map"
at 5,3 "click on a cell"
key super+g
wait_until is_open || fail "Super+g did not open"
key super+g
closed || fail "Super+g did not close"

# The map window: tiles in the node, draws the map, clicks jack in.
cmd jack 4,4
cmd map window
wait_until sh -c "$DECKWM_MSG get_tree | grep -q DeckMap" || fail "map window not managed"
mw=$(mp window)
[ "$mw" != 0 ] || fail "no map window id"
expect_eq "$($DECKWM_MSG get_tree | python3 -c 'import json,sys; c=[c for c in json.load(sys.stdin)["clients"] if c["class"] == "DeckMap"][0]; print(c["floating"], c["pid"], c["node"])')" \
    "False 0 4,4" "tiled, no pid, in the current node"
sleep 0.3
cmd screenshot "$shot"
read -r wx wy ww wh <<EOF
$(win_geom "$mw")
EOF
expect_eq "$(pixel "$wx" $((wy + wh / 2)))" 33ff66 "map window drawn (its border)"
# `map window` again doesn't open a second one.
cmd map window
expect_eq "$($DECKWM_MSG get_tree | python3 -c 'import json,sys; print(len([c for c in json.load(sys.stdin)["clients"] if c["class"] == "DeckMap"]))')" \
    1 "only one map window"
read -r x y <<EOF
$(cell window_cells 5,3)
EOF
xdotool mousemove "$x" "$y" click 1
at 5,3 "click in the map window"
# Closing it with kill must not kill deckwm. (`map window` focuses the
# existing one, wherever it is.)
cmd map window
expect_eq "$(cur)" 4,4 "map window brings you to it"
cmd kill
wait_until sh -c "! $DECKWM_MSG get_tree | grep -q DeckMap" || fail "kill did not close the map window"
kill -0 "$WM_PID" || fail "deckwm died closing its own window"
# Restart with the map window open leaves no placeholder behind.
cmd map window
wait_until sh -c "$DECKWM_MSG get_tree | grep -q DeckMap" || fail "map window not reopened"
$DECKWM_MSG -q restart || true
wait_for_log "restart: restored" || fail "no restore after restart"
wait_until $DECKWM_MSG -q get_version || fail "deckwm did not come back"
sleep 0.3
$DECKWM_MSG get_grid >/dev/null
$DECKWM_MSG get_tree | grep -q '"placeholder":true' && fail "placeholder left for the map window"
kill "$a_PID" "$b_PID"
stop_wm

printf 'compositor no\n' >"$DECKWM_TEST_TMP/cfg"
start_wm -c "$DECKWM_TEST_TMP/cfg"
$DECKWM_MSG map 2>&1 | grep -q compositor || fail "map without compositor: no reason"
$DECKWM_MSG -q map window && fail "map window without compositor"
stop_wm
