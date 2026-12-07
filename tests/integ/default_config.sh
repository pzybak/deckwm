# The shipped default config parses cleanly, both from data/config and
# from the copy embedded in the binary.
. "$DECKWM_TEST_LIB"

src_cfg="$(dirname "$DECKWM_TEST_LIB")/../../data/config"
"$DECKWM" -c "$src_cfg" --check-config >/dev/null || fail "data/config has errors: $("$DECKWM" -c "$src_cfg" --check-config)"

# No config anywhere: the built-in default is used.
export XDG_CONFIG_HOME="$DECKWM_TEST_TMP/empty-config-home"
export HOME="$DECKWM_TEST_TMP/empty-home"
export XDG_CONFIG_DIRS="$DECKWM_TEST_TMP/no-such-dir"
start_wm
wait_for_log "using the built-in default" || fail "did not fall back to the built-in config"
grep -q "deckwm \[warn\]" "$DECKWM_TEST_TMP/deckwm.log" && fail "built-in config produced warnings"
stop_wm
