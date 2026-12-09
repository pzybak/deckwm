# The deck console: apps and windows, `:` commands, `!` shell commands,
# dmenu over IPC, keys, clicks, history, and its look.
. "$DECKWM_TEST_LIB"

c() { $DECKWM_MSG -f "console.$1" get_diag; }
cmd() {
    $DECKWM_MSG "$@" >/dev/null 2>"$DECKWM_TEST_TMP/cmd.err" ||
        fail "command failed: $* ($(cat "$DECKWM_TEST_TMP/cmd.err"))"
}
shot="$DECKWM_TEST_TMP/shot.ppm"
pixel() { "$DECKWM_TESTCLIENT" --pixel "$shot" "$1" "$2"; }
is_open() { [ "$($DECKWM_MSG -f console.open get_diag)" = true ]; }
open_console() { cmd console "$@"; wait_until is_open || fail "console did not open"; }
closed() { wait_until sh -c "! [ \"\$($DECKWM_MSG -f console.open get_diag)\" = true ]"; }
type_text() { xdotool type --delay 15 -- "$1"; sleep 0.15; }
has_class() { $DECKWM_MSG get_tree | grep -q "\"class\":\"$1\""; }

# WSL puts Windows folders on $PATH; reading those is very slow and has
# nothing to do with the test.
PATH=$(printf '%s' "$PATH" | tr ':' '\n' | grep -v '^/mnt/' | paste -sd: -)
export PATH
# Only our own apps: a private XDG tree, and history in a private cache.
export XDG_DATA_HOME="$DECKWM_TEST_TMP/data" XDG_DATA_DIRS="$DECKWM_TEST_TMP/sys"
export XDG_CACHE_HOME="$DECKWM_TEST_TMP/cache"
mkdir -p "$XDG_DATA_HOME/applications" "$XDG_DATA_DIRS/applications"
app() {
    cat >"$XDG_DATA_HOME/applications/$1.desktop" <<EOF
[Desktop Entry]
Type=Application
Name=$2
Exec=$3
$4
EOF
}
app probe "Probe App" "$DECKWM_TESTCLIENT --class ProbeApp --title probe"
app hidden "Hidden App" "true" "NoDisplay=true"
app web "Web Browser" "$DECKWM_TESTCLIENT --class Web" "Keywords=internet;surf;"

# `!` commands run with the user's $SHELL: a stand-in that records each run.
mkdir -p "$DECKWM_TEST_TMP/shell"
cat >"$DECKWM_TEST_TMP/shell/fakesh" <<EOF
#!/bin/sh
printf '%s\n' "\$*" >>"$DECKWM_TEST_TMP/fakesh.log"
exec /bin/sh "\$@"
EOF
chmod +x "$DECKWM_TEST_TMP/shell/fakesh"
export SHELL="$DECKWM_TEST_TMP/shell/fakesh"

printf 'effects no\nbindsym Mod4+d console\n' >"$DECKWM_TEST_TMP/cfg"
start_wm -c "$DECKWM_TEST_TMP/cfg"
spawn_client a --class Notes --title "alpha notes"
sleep 0.2
cmd jack right

# --- Apps and windows, mixed: the window first with an empty query.
open_console
expect_eq "$(c mode)" apps "starts in apps mode"
expect_eq "$(c total)" 3 "one window and two apps (NoDisplay left out)"
expect_eq "$(c shown.0.kind)" WIN "open windows first"
expect_eq "$(c shown.0.name)" "alpha notes" "window title"
expect_eq "$(c shown.0.label)" "4,3·01" "window's node and tag"
# Keywords match too.
type_text surf
expect_eq "$(c selected)" "Web Browser" "keyword match"
xdotool key ctrl+u
sleep 0.1
type_text probe
expect_eq "$(c selected)" "Probe App" "typed query"
expect_eq "$(c matches)" 1 "one match"
xdotool key Return
closed || fail "Enter did not close the console"
wait_until has_class ProbeApp || fail "Enter did not launch the app"
grep -q "^1	app:probe.desktop$" "$XDG_CACHE_HOME/deckwm/history" || fail "pick not counted"

# A second launch shows the count; the right column says how often.
open_console
type_text prob
# The count, then the program, since "Probe App" doesn't name it.
expect_eq "$(c shown.0.right)" "1× ░ deckwm-testclient" "pick count and binary shown"
xdotool key Escape
closed || fail "Escape did not close"

# Enter on a window jacks in to it.
open_console
type_text alpha
expect_eq "$(c shown.0.kind)" WIN "window row"
xdotool key Return
closed || fail "window pick did not close"
expect_eq "$($DECKWM_MSG -f current.coords get_grid)" 4,3 "jacked in to the window's node"
expect_eq "$($DECKWM_MSG get_tree | grep -o '"class":"Notes"[^}]*"focused":true' | wc -l)" 1 \
    "window focused"

# --- Keys: Super+d toggles; arrows move; nothing matches.
xdotool key super+d
wait_until is_open || fail "Super+d did not open"
expect_eq "$(c selected)" "alpha notes" "last focused window first"
xdotool key Down
sleep 0.1
expect_eq "$(c selected)" "probe" "Down moves the selection"
xdotool key Up
sleep 0.1
type_text qqqqq
expect_eq "$(c matches)" 0 "nothing matches"
xdotool key Return
sleep 0.1
expect_eq "$(c error)" "nothing matches" "Enter with no match explains"
xdotool key super+d
closed || fail "Super+d did not close"

# --- `:` commands with completion and real state.
open_console command
expect_eq "$(c mode)" command "console command starts with :"
type_text "jack 5,"
$DECKWM_MSG get_diag | grep -q '"name":"jack 5,3"' || fail "no node completion"
xdotool key ctrl+u
type_text ":jack 9"
expect_eq "$(c shown.0.name)" "jack 9" "the typed command first"
c shown.0.right | grep -q "key 9.*unused" || fail "unused key not shown: $(c shown.0.right)"
xdotool key ctrl+u
sleep 0.1
type_text ":name lab"
xdotool key Return
closed || fail ":name did not run"
expect_eq "$($DECKWM_MSG -f current.name get_grid)" lab "node named from the console"
# Tab completes a command name; a bad command shows an error and stays.
open_console command
type_text "nam"
xdotool key Tab
sleep 0.1
expect_eq "$(c input)" ":name " "Tab completed"
xdotool key ctrl+u
type_text ":frobnicate"
xdotool key Return
sleep 0.1
is_open || fail "console closed on a bad command"
c error | grep -q . || fail "no error for a bad command"
xdotool key Escape
closed

# --- `!` shell commands, with the user's shell, kept in history.
open_console shell
c hint | grep -q "run with fakesh" || fail "hint doesn't name the user's shell: $(c hint)"
type_text "touch $DECKWM_TEST_TMP/shell-ran"
xdotool key Return
closed || fail "! did not close"
wait_until test -e "$DECKWM_TEST_TMP/shell-ran" || fail "shell command did not run"
grep -qx -- "-c touch $DECKWM_TEST_TMP/shell-ran" "$DECKWM_TEST_TMP/fakesh.log" ||
    fail "not run with \$SHELL: $(cat "$DECKWM_TEST_TMP/fakesh.log" 2>/dev/null)"
grep -q "sh:touch" "$XDG_CACHE_HOME/deckwm/history" || fail "shell command not in history"

# --- dmenu: pick, typed text, cancel.
dm() { printf 'one\ntwo\nthree\n' | $DECKWM_MSG console dmenu -p pick -l 5 >"$DECKWM_TEST_TMP/dm.out"; echo $? >"$DECKWM_TEST_TMP/dm.rc"; }
dm_done() { test -s "$DECKWM_TEST_TMP/dm.rc"; }
rm -f "$DECKWM_TEST_TMP/dm.rc"; dm &
wait_until is_open || fail "dmenu did not open"
expect_eq "$(c mode)" dmenu "dmenu mode"
expect_eq "$(c total)" 3 "three lines"
expect_eq "$(c shown.0.name)" one "input order kept"
type_text tw
xdotool key Return
wait_until dm_done || fail "dmenu did not answer"
expect_eq "$(cat "$DECKWM_TEST_TMP/dm.out")" two "dmenu printed the pick"
expect_eq "$(cat "$DECKWM_TEST_TMP/dm.rc")" 0 "dmenu exit status"
rm -f "$DECKWM_TEST_TMP/dm.rc"; dm &
wait_until is_open || fail "dmenu did not open again"
type_text "four"
xdotool key Return
wait_until dm_done || fail "dmenu did not answer typed text"
expect_eq "$(cat "$DECKWM_TEST_TMP/dm.out")" four "no match: the typed text"
rm -f "$DECKWM_TEST_TMP/dm.rc"; dm &
wait_until is_open || fail "dmenu did not open a third time"
xdotool key Escape
wait_until dm_done || fail "dmenu did not answer the cancel"
expect_eq "$(cat "$DECKWM_TEST_TMP/dm.rc")" 1 "cancel exits 1"
expect_eq "$(cat "$DECKWM_TEST_TMP/dm.out")" "" "nothing printed on cancel"

# --- Look and clicks: drawn at its place, under the bar; a click
# outside closes it; a click on a row runs it.
open_console
sleep 0.3
cmd screenshot "$shot"
rx=$(c rect.x) ry=$(c rect.y) rw=$(c rect.w) rh=$(c rect.h)
expect_eq "$ry" "$(wa y)" "hangs from the top of the work area"
expect_eq "$rw" $(( $(wa w) / 2 )) "half the work area wide"
expect_eq "$(pixel "$rx" $((ry + rh / 2)))" 33ff66 "border"
expect_eq "$(pixel $((rx + 3)) $((ry + 3)))" 33ff66 "DECK block"
xdotool mousemove 5 $(( $(wa y) + $(wa h) - 5 )) click 1
closed || fail "click outside did not close"
open_console
type_text probe
row_y=$((ry + rh * 5 / 22 + 2)) # middle of the first row
xdotool mousemove $((rx + 40)) "$row_y" click 1
closed || fail "click on a row did not run it"
wait_until sh -c "[ \$($DECKWM_MSG get_tree | grep -o ProbeApp | wc -l) -ge 2 ]" ||
    fail "row click did not launch"

# Size from the config.
printf 'effects no\nconsole width 800px\nconsole rows 4\n' >"$DECKWM_TEST_TMP/cfg"
cmd reload
open_console
expect_eq "$(c rect.w)" 800 "console width from config"
expect_eq "$(c rows)" 4 "rows from config"
xdotool key Escape
closed
pkill -f -- "--class ProbeApp"
kill "$a_PID"
stop_wm

# Without the compositor the console can't be drawn: say so.
printf 'compositor no\n' >"$DECKWM_TEST_TMP/cfg"
start_wm -c "$DECKWM_TEST_TMP/cfg"
$DECKWM_MSG -q console && fail "console opened without a compositor"
$DECKWM_MSG console 2>&1 | grep -q compositor || fail "no reason given"
printf 'x\n' | $DECKWM_MSG console dmenu && fail "dmenu without a compositor"
stop_wm
# --- Closed a while, the console frees its app and $PATH lists (a minute
# normally, shortened here); the next open builds them again.
printf 'effects no\n' >"$DECKWM_TEST_TMP/cfg"
export DECKWM_TEST_CONSOLE_IDLE_MS=300
start_wm -c "$DECKWM_TEST_TMP/cfg"
unset DECKWM_TEST_CONSOLE_IDLE_MS
cached_none() { [ "$($DECKWM_MSG -f console.cached get_diag)" = 0 ]; }
cached_none || fail "lists held before the first open"
open_console
expect_eq "$(c total)" 2 "two apps"
xdotool key Escape
closed || fail "Escape did not close"
[ "$($DECKWM_MSG -f console.cached get_diag)" -gt 0 ] || fail "lists dropped at once"
wait_until cached_none || fail "lists not freed after the console stayed closed"
open_console
expect_eq "$(c total)" 2 "apps listed again after the lists were freed"
type_text probe
expect_eq "$(c selected)" "Probe App" "an app found again"
xdotool key ctrl+u
type_text "!xdotoo"
$DECKWM_MSG get_diag | grep -q '"name":"xdotool"' || fail "\$PATH not listed after the free"
xdotool key Escape
closed
wait_until cached_none || fail "lists not freed after the second close"
# Reopened within the time, nothing is freed under the open console.
open_console
type_text "!xdotoo"
sleep 0.5
$DECKWM_MSG get_diag | grep -q '"name":"xdotool"' || fail "open console lost its list"
[ "$($DECKWM_MSG -f console.cached get_diag)" -gt 0 ] || fail "lists freed while open"
xdotool key Escape
closed
stop_wm
