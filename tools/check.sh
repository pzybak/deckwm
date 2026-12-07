#!/bin/sh
# Build and test the release and sanitizer builds. Extra args go to
# `meson test` (e.g. a test name). Exits non-zero if anything fails.
set -eu
cd "$(dirname "$0")/.."

[ -d build ] || meson setup build >/dev/null
[ -d build-asan ] || meson setup build-asan -Db_sanitize=address,undefined \
    -Dbuildtype=debug >/dev/null

rc=0
for b in build build-asan; do
    echo "== $b"
    if ! meson compile -C "$b" >"$b/compile.log" 2>&1; then
        grep -E 'error|warning' "$b/compile.log" | head -40
        exit 1
    fi
    st=0
    meson test -C "$b" --print-errorlogs "$@" >"$b/test.log" 2>&1 || st=$?
    grep -vE '^\[|^$|Full log written|^Ok:|^Expected Fail|^Unexpected Pass|^Skipped|^Timeout|^ninja' \
        "$b/test.log" | tr -d '\r' || true
    [ "$st" -eq 0 ] || rc=1
done
exit $rc
