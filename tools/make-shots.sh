#!/bin/sh
# Build deckwm and save PNG screenshots of every theme to docs/screenshots.
set -e
cd "$(dirname "$0")/.."
meson compile -C build >/dev/null
cc -O2 -o /tmp/ppm2png tools/ppm2png.c $(pkg-config --cflags --libs libpng)
rm -rf /tmp/shots
SHOTS_OUT=/tmp/shots DECKWM_TESTCLIENT=build/tests/deckwm-testclient \
    DECKWM_MSG=build/deckwm-msg sh tests/integ/run.sh build/deckwm tools/theme-shots.sh
mkdir -p docs/screenshots
for f in /tmp/shots/*.ppm; do
    /tmp/ppm2png "$f" "docs/screenshots/$(basename "$f" .ppm).png"
done
ls -la docs/screenshots
