# tools/t490-check.sh runs to the end in a session and writes a report
# with every section and real frame times (prompts are skipped without a
# terminal).
. "$DECKWM_TEST_LIB"
SRC="$(dirname "$DECKWM_TEST_LIB")/../.."
REPORT="$DECKWM_TEST_TMP/report.txt"
printf 'effects yes\n' >"$DECKWM_TEST_TMP/wm.conf"
start_wm -c "$DECKWM_TEST_TMP/wm.conf"
DECKWM_MSG="$DECKWM_MSG" setsid sh "$SRC/tools/t490-check.sh" "$REPORT" </dev/null \
    >"$DECKWM_TEST_TMP/t490.out" 2>&1 || fail "script failed: $(cat "$DECKWM_TEST_TMP/t490.out")"
for s in system compositor outputs "boot checks" status "frame times" "idle lock" "by hand" \
    "full diagnostics"; do
    grep -q "^== $s" "$REPORT" || fail "no '$s' section in the report"
done
grep -q '^renderer  llvmpipe' "$REPORT" || fail "no renderer: $(grep renderer "$REPORT")"
grep -Eq '^effects on   [0-9]+ frames, average [0-9.]+ ms' "$REPORT" ||
    fail "no frame times with effects: $(grep 'effects on' "$REPORT")"
grep -Eq '^effects off  [0-9]+ frames, average' "$REPORT" || fail "no frame times without effects"
grep -q '^ok    display ' "$REPORT" || fail "boot checks missing"
grep -q '"compositor":' "$REPORT" || fail "no diagnostics JSON"
expect_eq "$($DECKWM_MSG -f compositor.effects.enabled get_diag)" true "effects put back"
stop_wm
