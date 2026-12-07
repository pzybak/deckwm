#!/bin/sh
# Build deckwm and save PNG screenshots to docs/screenshots.
#   make-shots.sh       every theme (tools/theme-shots.sh)
#   make-shots.sh fx    effects and slides (tools/fx-shots.sh), plus 1:1
#                       crops so scanlines can be judged without scaling
#   make-shots.sh console   the deck console (tools/console-shots.sh),
#                       with 1:1 crops of the console
set -e
cd "$(dirname "$0")/.."
meson compile -C build >/dev/null
cc -O2 -o /tmp/ppm2png tools/ppm2png.c $(pkg-config --cflags --libs libpng)
rm -rf /tmp/shots
script=tools/theme-shots.sh
[ "${1:-}" = fx ] && script=tools/fx-shots.sh
[ "${1:-}" = console ] && script=tools/console-shots.sh
[ "${1:-}" = map ] && script=tools/map-shots.sh
[ "${1:-}" = osd ] && script=tools/osd-shots.sh
[ "${1:-}" = notify ] && script=tools/notify-shots.sh
[ "${1:-}" = lock ] && script=tools/lock-shots.sh
[ "${1:-}" = boot ] && script=tools/boot-shots.sh
[ "${1:-}" = setup ] && script=tools/setup-shots.sh
SHOTS_OUT=/tmp/shots DECKWM_TESTCLIENT=build/tests/deckwm-testclient \
    DECKWM_MSG=build/deckwm-msg DECKWM_NOTIFY=build/tests/deckwm-notify-test \
    DECKWM_FAKE_LOGIND=build/tests/fake-logind \
    sh tests/integ/run.sh build/deckwm "$script"
mkdir -p docs/screenshots
for f in /tmp/shots/*.ppm; do
    b=$(basename "$f" .ppm)
    /tmp/ppm2png "$f" "docs/screenshots/$b.png"
    case $b in
        *-fx-*) /tmp/ppm2png "$f" "docs/screenshots/$b-crop.png" 0 0 960 540 ;;
        console-*) /tmp/ppm2png "$f" "docs/screenshots/$b-crop.png" 440 0 1040 480 ;;
        osd-*-display) ;;
        notify-*-dnd) /tmp/ppm2png "$f" "docs/screenshots/$b-crop.png" 1120 0 800 60 ;;
        notify-*) /tmp/ppm2png "$f" "docs/screenshots/$b-crop.png" 1300 0 620 560 ;;
        osd-*) /tmp/ppm2png "$f" "docs/screenshots/$b-crop.png" 560 880 800 200 ;;
        boot-*-snapshot) /tmp/ppm2png "$f" "docs/screenshots/$b-crop.png" 460 880 1000 200 ;;
    esac
done
[ -f /tmp/shots/frame-times.txt ] && cp /tmp/shots/frame-times.txt docs/screenshots/
ls -la docs/screenshots
