# The built-in compositor: draws the screen with GL, unredirects
# fullscreen windows, and steps aside when it can't run.
. "$DECKWM_TEST_LIB"

d() { $DECKWM_MSG -f "compositor.$1" get_diag; }
shot="$DECKWM_TEST_TMP/shot.ppm"
pixel() { "$DECKWM_TESTCLIENT" --pixel "$shot" "$1" "$2"; }
cmd() { $DECKWM_MSG -q "$@" || fail "command failed: $*"; }

start_wm
expect_eq "$(d active)" true "compositor running"
# Exact colors below; effects are tested in effects.sh.
cmd effects off
expect_eq "$(d backend)" copy "copy backend under Xvfb (no DRI3)"
d renderer | grep -qi llvmpipe || fail "renderer: $(d renderer)"
# No Mesa disk shader cache in deckwm (its thread is named "...:disk$N"),
# while programs deckwm starts keep theirs.
grep -l 'disk\$' /proc/"$WM_PID"/task/*/comm 2>/dev/null | grep -q . &&
    fail "Mesa's shader-cache thread runs in deckwm"
cmd exec "env > $DECKWM_TEST_TMP/child.env"
wait_until test -s "$DECKWM_TEST_TMP/child.env" || fail "exec did not run"
grep -q MESA_SHADER_CACHE_DISABLE "$DECKWM_TEST_TMP/child.env" &&
    fail "started programs inherit the shader-cache switch"

spawn_client a --class A --size 400x300
spawn_client b --class B --size 400x300
sleep 0.3
cmd screenshot "$shot"
[ -s "$shot" ] || fail "no screenshot written"

# Pixels: the gap shows the background, frames show their colors, and the
# client's own (black) contents come through.
fa=$(frame_of "$a_WIN")
read -r ax ay aw ah <<EOF
$(win_geom "$fa")
EOF
fb=$(frame_of "$b_WIN")
read -r bx by bw bh <<EOF
$(win_geom "$fb")
EOF
# phosphor-green: the focused window has a bright border and inverted tag
# block; the unfocused one a dim border and no block.
expect_eq "$(pixel 2 2)" 010803 "background in the gap"
expect_eq "$(pixel "$bx" $((by + bh / 2)))" 33ff66 "focused border"
expect_eq "$(pixel $((bx + 2)) $((by + 3)))" 33ff66 "focused tag block"
expect_eq "$(pixel "$ax" $((ay + ah / 2)))" 1c8a3a "unfocused border"
expect_eq "$(pixel $((ax + 2)) $((ay + 3)))" 010803 "no tag block when unfocused"
expect_eq "$(pixel $((ax + aw / 2)) $((ay + ah / 2)))" 000000 "client contents"

# Focus change redraws: A gets the block.
cmd focus left
sleep 0.2
cmd screenshot "$shot"
expect_eq "$(pixel $((ax + 2)) $((ay + 3)))" 33ff66 "redraw after focus change"

# Frame timing is recorded.
[ "$(d frames)" -gt 0 ] || fail "no frames counted"

# A fullscreen window covering the screen is unredirected.
cmd fullscreen enable
sleep 0.2
expect_eq "$(d redirected)" false "fullscreen window unredirected"
expect_eq "$(printf '%d' "$(d unredirected_for)")" "$(printf '%d' "$(frame_of "$a_WIN")")" \
    "bypass target"
cmd fullscreen disable
sleep 0.2
expect_eq "$(d redirected)" true "compositing resumes after fullscreen"

# _NET_WM_BYPASS_COMPOSITOR=2 keeps a fullscreen window composited.
spawn_client keep --class Keep --fullscreen
xprop -id "$keep_WIN" -f _NET_WM_BYPASS_COMPOSITOR 32c -set _NET_WM_BYPASS_COMPOSITOR 2
sleep 0.2
expect_eq "$(d redirected)" true "bypass=2 window stays composited"
kill "$keep_PID"
kill "$a_PID" "$b_PID"
stop_wm

# "compositor no" in the config: deckwm runs without it.
printf 'compositor no\n' >"$DECKWM_TEST_TMP/nocomp"
start_wm -c "$DECKWM_TEST_TMP/nocomp"
expect_eq "$(d active)" false "compositor disabled by config"
spawn_client c --class C
wait_until win_mapped "$c_WIN" || fail "windows still work without the compositor"
kill "$c_PID"
stop_wm

# Another compositor owns _NET_WM_CM_S0: deckwm steps aside.
"$DECKWM_TESTCLIENT" --hold-selection _NET_WM_CM_S0 >/dev/null &
holder=$!
sleep 0.2
start_wm
expect_eq "$(d active)" false "deckwm yields to a running compositor"
grep -q "another compositor is running" "$DECKWM_TEST_TMP/deckwm.log" ||
    fail "no explanation logged"
stop_wm
kill "$holder"
