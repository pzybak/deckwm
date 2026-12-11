#!/bin/sh
# Integration test runner.
#   run.sh <path-to-deckwm> <test-script>
#
# Starts a private Xvfb (or Xephyr when DECKWM_TEST_XEPHYR=1, so you can
# watch), exports DECKWM and DISPLAY, runs the test script, then tears the
# server down. The test script is responsible for starting deckwm; helper
# functions are in lib.sh.
set -eu

DECKWM=$(realpath "$1")
TEST_SCRIPT=$(realpath "$2")
export DECKWM

HERE=$(dirname "$(realpath "$0")")
export DECKWM_TEST_LIB="$HERE/lib.sh"

TMPDIR=$(mktemp -d)
export DECKWM_TEST_TMP="$TMPDIR"
export XDG_RUNTIME_DIR="$TMPDIR/run"
mkdir -m 0700 "$XDG_RUNTIME_DIR"
# Keep tests off the real session and system buses (logind); tests that
# need one start their own.
unset DBUS_SESSION_BUS_ADDRESS
# Run from inside a deckwm session, deckwm-msg would otherwise talk to
# the real window manager (deckwm exports its socket to everything it
# starts) and the tests would drive it.
unset DECKWM_SOCK DECKWM_STATE_FD
# WSLg's Wayland socket isn't ours (xsecurelock refuses to lock with it).
unset WAYLAND_DISPLAY
export DBUS_SYSTEM_BUS_ADDRESS="unix:path=$TMPDIR/no-system-bus"
# No real profile or state. This boot counts as seen, so the boot panel
# only shows when a test asks for it (or something fails).
# No first-run wizard unless a test asks for it.
export DECKWM_NO_SETUP=1
# A home of its own too: deckwm falls back to ~/.config/deckwm/config,
# and reads ~/.cache and ~/.local/share (console history, apps).
export HOME="$TMPDIR/home"
mkdir "$HOME"
unset XDG_CACHE_HOME XDG_DATA_HOME
export XDG_CONFIG_HOME="$TMPDIR/xdg-config"
export XDG_STATE_HOME="$TMPDIR/xdg-state"
mkdir -p "$XDG_STATE_HOME/deckwm"
cat /proc/sys/kernel/random/boot_id >"$XDG_STATE_HOME/deckwm/last-boot" 2>/dev/null || true

# Pick a free display number. High numbers avoid any real session (WSLg
# and desktops use :0).
n=90
while [ -e "/tmp/.X11-unix/X$n" ] || [ -e "/tmp/.X$n-lock" ]; do
    n=$((n + 1))
done
export DISPLAY=":$n"

# Listen only on the Linux abstract socket. Some environments (WSL) mount
# /tmp/.X11-unix without the sticky bit, and X refuses to bind there.
# -displayfd makes the server write its display number once it is ready.
READY="$TMPDIR/ready"
: >"$READY"
SIZE=${DECKWM_TEST_SIZE:-1920x1080}
# 157 DPI matches the target ThinkPad T490 panel (14", 1920x1080).
DPI=${DECKWM_TEST_DPI:-157}
if [ "${DECKWM_TEST_XEPHYR:-0}" = 1 ]; then
    Xephyr "$DISPLAY" -screen "$SIZE" -dpi "$DPI" -ac -br -noreset \
        -displayfd 3 3>"$READY" >"$TMPDIR/x.log" 2>&1 &
else
    Xvfb "$DISPLAY" -screen 0 "${SIZE}x24" -dpi "$DPI" -noreset \
        -nolisten tcp -nolisten unix +extension Composite \
        -displayfd 3 3>"$READY" >"$TMPDIR/x.log" 2>&1 &
fi
XPID=$!

cleanup() {
    kill "$XPID" 2>/dev/null || true
    wait "$XPID" 2>/dev/null || true
    rm -rf "$TMPDIR"
}
trap cleanup EXIT INT TERM

# Wait until the server reports it is ready.
i=0
while [ ! -s "$READY" ]; do
    i=$((i + 1))
    if [ "$i" -gt 100 ]; then
        echo "X server did not start:" >&2
        cat "$TMPDIR/x.log" >&2
        exit 1
    fi
    sleep 0.05
done

sh "$TEST_SCRIPT"
