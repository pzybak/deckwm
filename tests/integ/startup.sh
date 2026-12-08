# The startup profile (slots, launching, matching, timeout, floats and the
# scratchpad), :snapshot and starting again from what it wrote, the boot
# panel (first login after a boot, failures, `boot no`) and :diag.
. "$DECKWM_TEST_LIB"

cmd() {
    $DECKWM_MSG "$@" >/dev/null 2>"$DECKWM_TEST_TMP/cmd.err" ||
        fail "command failed: $* ($(cat "$DECKWM_TEST_TMP/cmd.err"))"
}
t() { $DECKWM_MSG -f "$1" get_tree; }
d() { $DECKWM_MSG -f "$1" get_diag; }
# client CLASS FIELD [NTH]: a field of the NTH client of that class.
client() {
    n=$($DECKWM_MSG -n clients get_tree)
    i=0
    k=0
    while [ "$i" -lt "$n" ]; do
        if [ "$(t "clients.$i.class")" = "$1" ]; then
            [ "$k" -eq "${3:-0}" ] && { t "clients.$i.$2"; return 0; }
            k=$((k + 1))
        fi
        i=$((i + 1))
    done
    return 1
}
count() {
    n=$($DECKWM_MSG -n clients get_tree)
    i=0
    k=0
    while [ "$i" -lt "$n" ]; do
        [ "$(t "clients.$i.class")" = "$1" ] && k=$((k + 1))
        i=$((i + 1))
    done
    echo "$k"
}
has() { [ "$(count "$1")" -ge "${2:-1}" ]; }
# near A B MESSAGE: numbers within 0.001.
near() {
    awk -v a="$1" -v b="$2" 'BEGIN { d = a - b; exit !(d < 0.001 && d > -0.001) }' ||
        fail "$3: expected $2, got $1"
}
mode_is() { [ "$(d boot.mode)" = "$1" ]; }
# wait_long CMD...: like wait_until, for up to 12 s.
wait_long() {
    tries=240
    while [ "$tries" -gt 0 ]; do
        "$@" >/dev/null 2>&1 && return 0
        tries=$((tries - 1))
        sleep 0.05
    done
    return 1
}
kill_apps() {
    pkill -f -- "--class app" 2>/dev/null || true
    sleep 0.2
}
# The label and state of every boot check, one per line.
checks() {
    n=$($DECKWM_MSG -n boot.checks get_diag)
    i=0
    while [ "$i" -lt "$n" ]; do
        echo "$(d "boot.checks.$i.state") $(d "boot.checks.$i.label") $(d "boot.checks.$i.text")"
        i=$((i + 1))
    done
}

CONF="$DECKWM_TEST_TMP/wm.conf"
cat >"$CONF" <<'EOF'
effects no
EOF
PROFILE="$XDG_CONFIG_HOME/deckwm/profile"
mkdir -p "$XDG_CONFIG_HOME/deckwm"
cat >"$PROFILE" <<'EOF'
app a class appA exec $DECKWM_TESTCLIENT --class appA
app b class appB exec $DECKWM_TESTCLIENT --class appB
app slow class appSlow exec sleep 1.5; exec $DECKWM_TESTCLIENT --class appSlow
app never class appNever exec true
app f class appF exec $DECKWM_TESTCLIENT --class appF
node 1,1 name main h[ a 60% v[ b slow ] ]
node 2,1 name side h[ a never ]
float 2,1 f 100,120 400x300
scratch b 50,60 500x250
focus 1,1
profile timeout 5
EOF

# --- Login: slots wait, apps start and land where the profile says.
start_wm -c "$CONF"
wait_for_log "profile: starting 7 windows" || fail "profile not applied"
expect_eq "$($DECKWM_MSG -f current.coords get_grid)" 1,1 "focus 1,1"
expect_eq "$($DECKWM_MSG -f current.name get_grid)" main "node named"
$DECKWM_MSG get_tree | grep -q '"waiting":"slow"' || fail "no waiting slot for slow"
wait_long has appSlow || fail "slow app never arrived"
wait_until has appA 2 || fail "two appA windows"
wait_until has appB 2 || fail "two appB windows"
wait_until has appF || fail "appF"
$DECKWM_MSG get_tree | grep -q '"waiting":"slow"' && fail "slow slot still waiting"
expect_eq "$(t tree.layout)" splith "root layout"
expect_eq "$(t tree.children.0.class)" appA "first slot"
near "$(t tree.children.0.percent)" 0.6 "60% share"
expect_eq "$(t tree.children.1.layout)" splitv "inner layout"
expect_eq "$(t tree.children.1.children.0.class)" appB "inner first"
expect_eq "$(t tree.children.1.children.1.class)" appSlow "inner second"
# A real window has focus, not an empty slot.
expect_eq "$(t tree.children.0.placeholder)" false "no placeholder left"
$DECKWM_MSG get_tree | grep -q '"focused":true' || fail "nothing focused"
# The float and the scratchpad window, matched to their own launches.
expect_eq "$(client appF node)" 2,1 "float on 2,1"
expect_eq "$(client appF floating)" true "float floats"
sb=0
[ "$(client appB scratchpad 0)" = true ] && sb=1
[ "$(client appB scratchpad 1)" = true ] && sb=$((sb + 1))
expect_eq "$sb" 1 "one appB in the scratchpad"
# The slot nothing fills goes away after the timeout.
wait_long sh -c "grep -q 'never did not open a window within 5 s' '$DECKWM_TEST_TMP/deckwm.log'" ||
    fail "never slot did not time out"
cmd jack 2,1
expect_eq "$(t tree.children.0.class)" appA "side keeps appA"
expect_eq "$($DECKWM_MSG -n tree.children get_tree)" 1 "the never slot is gone"
geo=$(win_geom "$(frame_of "$(client appF window)")")
expect_eq "$geo" "100 120 400 300" "float placed relative to the output"
# No boot panel: this boot was seen and nothing failed.
expect_eq "$(d boot.mode)" hidden "no boot panel"
checks | grep -q '^warn profile 6/7 ' || fail "profile line: $(checks | grep profile)"

# --- :diag: the same checks live, plus frames, deckwm and the log.
cmd diag
expect_eq "$(d boot.mode)" diag "diag open"
checks | grep -q '^ok frames ' || fail "no frames line"
checks | grep -q '^ok deckwm pid ' || fail "no deckwm line"
checks | grep -q '^warn log 1 warning' || fail "log line: $(checks | grep log)"
checks | grep -q 'never did not open' || fail "recent warning not listed"
xdotool key Escape
wait_until mode_is hidden || fail "Escape did not close diag"

# --- :snapshot writes the layout; the old file is kept.
cmd jack 1,1
cmd snapshot
[ -f "$PROFILE.bak" ] || fail "no backup"
grep -q '^app slow ' "$PROFILE.bak" || fail "backup is not the old profile"
cp "$PROFILE" "$DECKWM_TEST_TMP/snap1"
grep -q '^node 1,1 name main h\[ appa 60% v\[ appb 50% appslow 50% \] 40% \]$' "$PROFILE" ||
    fail "node 1,1 line: $(grep '^node 1,1' "$PROFILE")"
grep -q '^node 2,1 name side h\[ appa \]$' "$PROFILE" ||
    fail "node 2,1 line: $(grep '^node 2,1' "$PROFILE")"
grep -q '^float 2,1 appf 100,120 400x300$' "$PROFILE" || fail "float line: $(grep float "$PROFILE")"
grep -q '^scratch appb ' "$PROFILE" || fail "no scratch line"
grep -q '^focus 1,1$' "$PROFILE" || fail "no focus line"
grep -q "^app appa class appA exec .*deckwm-testclient --class appA\$" "$PROFILE" ||
    fail "app line: $(grep '^app appa' "$PROFILE")"
expect_eq "$(d osd.kind)" message "snapshot readout"

# --- Restart: nothing starts again.
$DECKWM_MSG -q restart || true
wait_for_log "restart: restored" || fail "no restart"
wait_until $DECKWM_MSG -q get_version || fail "IPC not back after restart"
expect_eq "$($DECKWM_MSG -f current.coords get_grid)" 1,1 "same node after restart"
sleep 0.5
expect_eq "$(count appA)" 2 "no new windows after restart"
expect_eq "$(d boot.mode)" hidden "no panel after restart"
stop_wm
kill_apps

# --- The next login from the snapshot: the same layout again.
start_wm -c "$CONF"
wait_long sh -c "[ \$($DECKWM_MSG get_tree | grep -o '\"waiting\":\"[a-z]*\"' | wc -l) -eq 0 ] &&
    [ \$($DECKWM_MSG -n clients get_tree) -ge 6 ]" || fail "snapshot apps did not all arrive"
expect_eq "$($DECKWM_MSG -f current.coords get_grid)" 1,1 "focus from the snapshot"
expect_eq "$(t tree.children.0.class)" appA "restored first"
near "$(t tree.children.0.percent)" 0.6 "restored share"
expect_eq "$(t tree.children.1.children.1.class)" appSlow "restored inner"
expect_eq "$(client appF floating)" true "restored float"
cmd snapshot
diff "$DECKWM_TEST_TMP/snap1" "$PROFILE" | grep -v '^[<>] #' | grep -q '^[<>]' &&
    fail "second snapshot differs: $(diff "$DECKWM_TEST_TMP/snap1" "$PROFILE")"
stop_wm
kill_apps
rm -f "$PROFILE" "$PROFILE.bak"

# --- A failure shows the boot panel even on a seen boot; it hides itself.
cat >"$CONF" <<'EOF'
effects no
bindsim Mod4+q kill
EOF
start_wm -c "$CONF"
wait_until mode_is boot || fail "no panel for a failure"
checks | grep -q '^fail config wm.conf:2: unknown directive "bindsim"' ||
    fail "config failure line: $(checks | grep config)"
checks | grep -q '^ok display ' || fail "no display line"
checks | grep -q '^ok compositor ' || fail "no compositor line"
expect_eq "$(d boot.sticky)" true "a failure panel stays"
# It outlives the 3 s after the last check (sound waits 3 s here)...
wait_long sh -c "! $DECKWM_MSG get_diag | grep -q '\"state\":\"wait\"'" ||
    fail "checks never finished"
sleep 3.5
expect_eq "$(d boot.mode)" boot "failure panel still up"
# ...and takes the keyboard: a modifier alone doesn't close it, a key does.
xdotool key Super_L
sleep 0.2
expect_eq "$(d boot.mode)" boot "a lone modifier closed it"
xdotool key space
wait_until mode_is hidden || fail "a key did not close the failure panel"
stop_wm
# A click closes it too.
start_wm -c "$CONF"
wait_until mode_is boot || fail "no panel for a failure (again)"
xdotool mousemove 5 1000 click 1
wait_until mode_is hidden || fail "a click did not close the failure panel"
stop_wm

# --- First login after a boot: the panel, once.
printf 'effects no\n' >"$CONF"
rm -f "$XDG_STATE_HOME/deckwm/last-boot"
start_wm -c "$CONF"
wait_until mode_is boot || fail "no panel at the first login"
expect_eq "$(d boot.first_login)" true "first login"
cmp -s /proc/sys/kernel/random/boot_id "$XDG_STATE_HOME/deckwm/last-boot" ||
    fail "boot id not recorded"
stop_wm
start_wm -c "$CONF"
sleep 0.3
expect_eq "$(d boot.mode)" hidden "no panel at the second login"
stop_wm

# --- boot no.
rm -f "$XDG_STATE_HOME/deckwm/last-boot"
printf 'effects no\nboot no\n' >"$CONF"
start_wm -c "$CONF"
sleep 0.3
expect_eq "$(d boot.mode)" hidden "boot no"
expect_eq "$(d boot.first_login)" true "still counted as the first login"
stop_wm

# --- A waiting slot's countdown repaints only the slot, not the whole
# screen. (Effects on: partial redraws then work without buffer age.)
cat >"$PROFILE" <<'EOF'
app wait class appWait exec sleep 9
node 1,1 h[ wait ]
focus 1,1
profile timeout 8
EOF
printf 'effects yes\nboot no\n' >"$CONF"
start_wm -c "$CONF"
wait_for_log "profile: starting 1 windows" || fail "profile with a waiting slot not applied"
# (Asked by startup.c: a key with a dot, so grep, not -f.)
asked() {
    v=$($DECKWM_MSG get_diag | grep -o '"startup\.c":[0-9]*' | cut -d: -f2)
    echo "${v:-0}"
}
# Both counts from one snapshot: a frame between two queries would skew it.
whole() {
    $DECKWM_MSG get_diag >"$DECKWM_TEST_TMP/diag.json"
    f=$(grep -o '"frames":[0-9]*' "$DECKWM_TEST_TMP/diag.json" | head -n 1 | cut -d: -f2)
    p=$(grep -o '"partial":[0-9]*' "$DECKWM_TEST_TMP/diag.json" | head -n 1 | cut -d: -f2)
    echo $((f - p))
}
sleep 1.5
w0=$(whole) a0=$(asked)
sleep 2.2
$DECKWM_MSG get_tree | grep -q '"waiting":"wait"' || fail "slot stopped waiting"
[ "$(asked)" -gt "$a0" ] || fail "the slot's countdown was not repainted"
expect_eq "$(whole)" "$w0" "whole-screen redraws while a slot waits"
stop_wm
rm -f "$PROFILE"
