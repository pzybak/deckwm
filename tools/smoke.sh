#!/bin/sh
# Manual smoke test with real applications. Run inside a deckwm session
# (or a nested one: DECKWM_TEST_XEPHYR=1 ... ) and answer each prompt.
# Apps that aren't installed are skipped.
set -u

pass=0
failn=0
skipped=0

ask() {
    printf '\n>>> %s\n    [y = works, n = broken, s = skip] ' "$1"
    read -r answer
    case "$answer" in
        y*) pass=$((pass + 1)) ;;
        n*) failn=$((failn + 1)); echo "    noted: $1" >>"${TMPDIR:-/tmp}/deckwm-smoke-failures" ;;
        *) skipped=$((skipped + 1)) ;;
    esac
}

have() { command -v "$1" >/dev/null 2>&1; }

run() {
    name=$1
    shift
    if ! have "$1"; then
        echo "--- $name: $1 not installed, skipping"
        skipped=$((skipped + 1))
        return 1
    fi
    echo "--- $name"
    "$@" >/dev/null 2>&1 &
    APP_PID=$!
    sleep 3
    return 0
}

stop() { kill "$APP_PID" 2>/dev/null; wait "$APP_PID" 2>/dev/null; }

rm -f "${TMPDIR:-/tmp}/deckwm-smoke-failures"

if run firefox firefox --new-instance --profile "$(mktemp -d)"; then
    ask "Firefox tiles. Ctrl+O opens a dialog that floats centered over it."
    ask "A YouTube video's fullscreen button covers the whole screen; Esc restores the tile."
    stop
fi

if run "GTK file chooser" zenity --file-selection; then
    ask "The file chooser floats centered and typing goes into it."
    stop
fi

if run "Electron (VS Code)" code --new-window --disable-gpu-sandbox; then
    ask "VS Code tiles; its menus and tooltips open where you click."
    stop
fi

if run "Java Swing" jconsole; then
    ask "jconsole draws its contents (not a grey box) and clicks focus it."
    stop
fi

if have mpv; then
    clip="${SMOKE_VIDEO:-}"
    if [ -n "$clip" ] && run mpv mpv --fs "$clip"; then
        ask "mpv starts fullscreen; 'f' toggles back to a tile."
        stop
    else
        echo "--- mpv: set SMOKE_VIDEO=/path/to/video to test"
        skipped=$((skipped + 1))
    fi
fi

if run "terminal resize" deckwm-terminal; then
    ask "Run 'stty size', then resize the tile with \$mod+Ctrl+l; 'stty size' changes."
    stop
fi

echo
echo "passed: $pass  broken: $failn  skipped: $skipped"
[ "$failn" -eq 0 ] || { echo "broken items:"; cat "${TMPDIR:-/tmp}/deckwm-smoke-failures"; exit 1; }
