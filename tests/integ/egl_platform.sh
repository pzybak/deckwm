# EGL platform choice: XCB by default; the Xlib platform (taken when XCB
# only has a software renderer and Xlib has the GPU, as with NVIDIA's
# driver) draws the same screen. Under Xvfb both are llvmpipe, so XCB
# stays and Xlib is forced here.
. "$DECKWM_TEST_LIB"

d() { $DECKWM_MSG -f "compositor.$1" get_diag; }
shot="$DECKWM_TEST_TMP/shot.ppm"
pixel() { "$DECKWM_TESTCLIENT" --pixel "$shot" "$1" "$2"; }
cmd() { $DECKWM_MSG -q "$@" || fail "command failed: $*"; }

# No GPU on either platform: XCB is kept.
start_wm
expect_eq "$(d platform)" xcb "XCB when neither platform has a GPU"
grep -q 'using Xlib' "$DECKWM_TEST_TMP/deckwm.log" && fail "switched to Xlib without a GPU"
stop_wm

export DECKWM_EGL_PLATFORM=xlib
start_wm
expect_eq "$(d active)" true "compositor running on Xlib"
expect_eq "$(d platform)" xlib "Xlib platform"
cmd effects off
spawn_client a --class A --size 400x300
sleep 0.3
cmd screenshot "$shot"
fa=$(frame_of "$a_WIN")
read -r ax ay aw ah <<EOF2
$(win_geom "$fa")
EOF2
expect_eq "$(pixel 2 2)" 010803 "background in the gap"
expect_eq "$(pixel "$ax" $((ay + ah / 2)))" 33ff66 "focused border"
expect_eq "$(pixel $((ax + aw / 2)) $((ay + ah / 2)))" 000000 "client contents"
# Windows come and go (pixmaps named and freed across both connections).
cmd kill
sleep 0.3
spawn_client b --class B --size 400x300
sleep 0.3
kill -0 "$WM_PID" || fail "deckwm died"
expect_eq "$(d active)" true "compositor still running"
stop_wm
