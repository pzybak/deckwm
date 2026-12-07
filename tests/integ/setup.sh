# deckwm-setup: started at a login without a config (default, step by
# step with a live preview, quitting, the terminal closing), and run on an
# existing config (only changed lines rewritten, .bak kept, quitting
# without saving puts the old look back). Driven with real keys in xterm.
. "$DECKWM_TEST_LIB"
command -v xterm >/dev/null || { echo "xterm not installed; skipping"; exit 77; }
unset DECKWM_NO_SETUP
export TERMINAL=xterm
SRC="$(dirname "$DECKWM_TEST_LIB")/../.."
SETUP="$(dirname "$DECKWM")/deckwm-setup"
CFG="$XDG_CONFIG_HOME/deckwm/config"
LOG="$DECKWM_TEST_TMP/deckwm.log"

xterm_up() { $DECKWM_MSG get_tree | grep -q '"class":"XTerm"'; }
xterm_gone() { ! xterm_up; }
lines() { grep -c -- "$1" "$LOG"; }
# wait_lines PATTERN N: until the log has at least N lines matching.
wait_lines() { wait_until sh -c "[ \$(grep -c -- '$1' '$LOG') -ge $2 ]"; }
# The wizard draws a moment after its window maps.
wizard() {
    wait_until xterm_up || fail "no wizard window"
    sleep 1.2
}
keys() {
    for k in "$@"; do
        xdotool key "$k"
        sleep 0.12
    done
}

# --- First login without a config: the wizard starts; Enter = default.
start_wm
wait_for_log "starting deckwm-setup" || fail "setup not started at the first login"
wizard
keys Return
wait_until test -f "$CFG" || fail "no config written"
cmp -s "$CFG" "$SRC/data/config" || fail "the default config was not written as shipped"
wait_for_log "config reloaded" || fail "deckwm did not reload"
wait_until xterm_gone || fail "the wizard did not close"
stop_wm

# --- A config exists now: no wizard.
start_wm
sleep 0.8
grep -q "starting deckwm-setup" "$LOG" && fail "wizard started with a config there"
stop_wm

# --- Step by step: a live preview, then save.
rm -f "$CFG"
start_wm
wizard
keys Down Return        # start -> checks
keys Tab Tab            # checks -> keys -> look
keys Right              # the next theme
wait_lines "config previewed" 1 || fail "no live preview"
theme=$(sed -n 's/.*theme \([a-z-]*\) from .*/\1/p' "$LOG" | tail -n 1)
[ -n "$theme" ] && [ "$theme" != phosphor-green ] || fail "preview did not change the theme ($theme)"
keys Down Right         # text size 9 -> 10
wait_lines "config previewed" 2 || fail "no second preview"
keys s
wait_until test -f "$CFG" || fail "step-by-step config not saved"
wait_until xterm_gone || fail "the wizard did not close after saving"
grep -qx "theme $theme" "$CFG" || fail "theme not saved: $(grep '^theme' "$CFG")"
grep -qx "font_size 10" "$CFG" || fail "font size not saved: $(grep '^font_size' "$CFG")"
head -n 1 "$CFG" | grep -qx "# deckwm config" || fail "the default's comments were lost"
expect_eq "$(diff "$SRC/data/config" "$CFG" | grep -c '^>')" 2 "only the two lines changed"
[ -f "$CFG.bak" ] && fail "a backup of nothing"
[ -f "$CFG.setup-preview" ] && fail "preview file left behind"
wait_for_log "config reloaded" || fail "no reload after saving"
stop_wm

# --- An existing config of your own.
cat >"$CFG" <<'EOF'
# mine
set $mod Mod4
effects yes
bindsym $mod+Return exec xterm
boot no
EOF
cp "$CFG" "$DECKWM_TEST_TMP/mine"
start_wm
sleep 0.5
xterm -e "$SETUP" &
wizard
keys Tab Tab Down Down space   # look: effects off
wait_lines "config previewed" 1 || fail "no preview of effects"
expect_eq "$($DECKWM_MSG -f compositor.effects.enabled get_diag)" false "effects off in the preview"
keys q y
wait_until xterm_gone || fail "quit did not close"
wait_lines "config previewed" 2 || fail "quitting did not end the preview"
expect_eq "$($DECKWM_MSG -f compositor.effects.enabled get_diag)" true "old look back after quitting"
cmp -s "$CFG" "$DECKWM_TEST_TMP/mine" || fail "quitting changed the config"
xterm -e "$SETUP" &
wizard
# Past the look step to bar, then back with Shift+Tab and Backspace.
keys Tab Tab Tab shift+Tab BackSpace Tab Down Down space s
wait_until xterm_gone || fail "save did not close"
expect_eq "$(cat "$CFG")" "$(sed 's/^effects yes$/effects no/' "$DECKWM_TEST_TMP/mine")" \
    "only the effects line changed"
cmp -s "$CFG.bak" "$DECKWM_TEST_TMP/mine" || fail "no backup of the old config"
stop_wm
rm -f "$CFG" "$CFG.bak"

# --- First login, wizard quit: the default is written anyway.
start_wm
wizard
keys q
wait_until test -f "$CFG" || fail "quitting the first run wrote no config"
cmp -s "$CFG" "$SRC/data/config" || fail "quitting did not write the default"
wait_until xterm_gone || fail "the wizard did not close on q"
stop_wm
rm -f "$CFG"

# --- First login, terminal closed: the default is written too.
start_wm
wizard
pkill -x xterm
wait_until test -f "$CFG" || fail "closing the terminal wrote no config"
cmp -s "$CFG" "$SRC/data/config" || fail "closing the terminal did not write the default"
stop_wm
