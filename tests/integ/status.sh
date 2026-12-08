# Data providers: deckwm-msg get_status reports live values from (fake)
# /sys and /proc, and volume follows the sound server across restarts.
. "$DECKWM_TEST_LIB"

s() { $DECKWM_MSG -f "$1" get_status; }
SYS="$DECKWM_TEST_TMP/sys"
put() { mkdir -p "$(dirname "$SYS$1")"; printf '%s\n' "$2" >"$SYS$1"; }

put /sys/class/power_supply/BAT0/type Battery
put /sys/class/power_supply/BAT0/status Discharging
put /sys/class/power_supply/BAT0/energy_now 37000000
put /sys/class/power_supply/BAT0/energy_full 50000000
put /sys/class/power_supply/BAT0/power_now 9250000
put /sys/class/power_supply/AC/type Mains
put /sys/class/power_supply/AC/online 0
put /sys/class/backlight/intel_backlight/brightness 9600
put /sys/class/backlight/intel_backlight/max_brightness 19200
put /sys/class/net/wg0/operstate unknown
put /proc/stat "cpu 1 1 1 1"
put /proc/meminfo "MemTotal: 16000000 kB"
export DECKWM_SYSROOT="$SYS"

# The sound server's socket appears through a symlink the test controls,
# so deckwm starts with no server and must find it once it shows up.
# (A relay process can't be used: PulseAudio checks peer credentials.)
REAL=${PULSE_SERVER#unix:}
LINK="$DECKWM_TEST_TMP/pulse.sock"
have_pulse=0
if [ -n "$REAL" ] && [ -S "$REAL" ]; then
    have_pulse=1
    export DECKWM_PULSE_SERVER="unix:$LINK"
fi

# deckwm's threads, and their names (Mesa names most of its own).
threads() { ls "/proc/$WM_PID/task" | wc -l; }
thread_names() { cat "/proc/$WM_PID/task"/*/comm | sort | uniq -c | tr -s ' \n' ' '; }
# The sound server is watched from deckwm's own loop: libpulse's thread
# ("threaded-ml") must never show up.
no_pulse_thread() {
    ! grep -qx threaded-ml "/proc/$WM_PID/task"/*/comm || fail "libpulse runs a thread: $(thread_names)"
}

start_wm
n_start=$(threads)
echo "threads at start: $n_start: $(thread_names)" >&2
no_pulse_thread
expect_eq "$(s battery.percent)" 74 "battery percent"
expect_eq "$(s battery.state)" discharging "battery state"
expect_eq "$(s battery.minutes_left)" 240 "time remaining"
expect_eq "$(s backlight)" 50 "backlight"
expect_eq "$(s vpn)" wg0 "vpn"
# The bar's 2 s sample leaves out what the default bar doesn't show (the
# backlight, the VPN); get_status reads everything when asked.
put /sys/class/backlight/intel_backlight/brightness 4800
expect_eq "$(s backlight)" 25 "backlight read on request"

# Plugging in the charger shows within one sampling interval.
put /sys/class/power_supply/BAT0/status Charging
put /sys/class/power_supply/AC/online 1
wait_until sh -c "[ \"\$($DECKWM_MSG -f battery.state get_status)\" = charging ]" ||
    fail "charging not picked up"
expect_eq "$(s battery.ac)" true "AC online"

if [ "$have_pulse" = 1 ]; then
    # No server yet (as when pipewire starts after deckwm).
    expect_eq "$(s volume.known)" false "no server, no volume"
    # The server appears: deckwm connects within its retry interval.
    ln -s "$REAL" "$LINK"
    tries=0
    while [ "$(s volume.known)" != true ] && [ $tries -lt 80 ]; do
        sleep 0.1
        tries=$((tries + 1))
    done
    expect_eq "$(s volume.known)" true "connected once the server appeared"
    v=$(s volume.percent)
    [ "$v" -ge 0 ] && [ "$v" -le 150 ] || fail "volume out of range: $v"
    grep -q "volume: connected" "$DECKWM_TEST_TMP/deckwm.log" || fail "no connect log line"
    echo "threads connected: $(threads): $(thread_names)" >&2
    no_pulse_thread
    # Mesa's threads (llvmpipe here) are there either way; connecting
    # adds none.
    expect_eq "$(threads)" "$n_start" "threads after connecting"
else
    echo "no sound server: skipping volume checks" >&2
fi
stop_wm

# Without the compositor nothing starts Mesa, so deckwm is one thread,
# talking to the sound server included.
printf 'compositor no\n' >"$DECKWM_TEST_TMP/nocomp"
start_wm -c "$DECKWM_TEST_TMP/nocomp"
if [ "$have_pulse" = 1 ]; then
    wait_until sh -c "[ \"\$($DECKWM_MSG -f volume.known get_status)\" = true ]" ||
        fail "no sound server without the compositor"
fi
sleep 0.3
echo "threads without the compositor: $(threads): $(thread_names)" >&2
expect_eq "$(threads)" 1 "threads without the compositor"
stop_wm
