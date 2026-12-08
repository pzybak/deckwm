# deckwm-msg can reach deckwm and read its state.
. "$DECKWM_TEST_LIB"

start_wm
sock="$XDG_RUNTIME_DIR/deckwm/ipc-$DISPLAY"
[ -S "$sock" ] || fail "socket $sock missing"
perms=$(stat -c %a "$sock")
expect_eq "$perms" 600 "socket permissions"
expect_eq "$(stat -c %a "$XDG_RUNTIME_DIR/deckwm")" 700 "socket dir permissions"

expect_eq "$($DECKWM_MSG -f version get_version)" "$($DECKWM --version | cut -d' ' -f2)" "version"
expect_eq "$($DECKWM_MSG -n clients get_tree)" 0 "empty tree"

spawn_client a
wait_for_log "managed $a_WIN" || fail "client not managed"
expect_eq "$($DECKWM_MSG -n clients get_tree)" 1 "one client"
expect_eq "$(printf '0x%08x' "$($DECKWM_MSG -f clients.0.window get_tree)")" "$a_WIN" "client window id"

$DECKWM_MSG -q nop || fail "nop command failed"
status=0
$DECKWM_MSG -q definitely-not-a-command || status=$?
expect_eq "$status" 2 "unknown command exit status"

# Garbage on the socket must not take deckwm down.
printf 'garbage garbage garbage' | timeout 2 nc -N -U "$sock" >/dev/null 2>&1 || true
# A header claiming an oversized payload must be rejected, not buffered.
printf 'DKWM\377\377\377\177\000\000\000\000' | timeout 2 nc -N -U "$sock" >/dev/null 2>&1 || true
$DECKWM_MSG -q get_version || fail "deckwm unresponsive after bad client"
# Many requests in one go. deckwm answers them all, but once 4 MiB of
# replies wait unread it stops taking requests until the client reads, so
# a stuck client can't make it hold more; other clients still get answers.
# MODE read: read while sending; late: read only after 2 s; shut: also
# shut down writing first (the last replies still arrive).
pipelined() {
    python3 - "$sock" "$1" <<'EOF'
import socket, struct, sys, threading, time
path, mode = sys.argv[1], sys.argv[2]
n = 100000
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.connect(path)
got = bytearray()
def reader():
    while True:
        try:
            b = s.recv(1 << 16)
        except OSError:
            return
        if not b:
            return
        got.extend(b)
req = b"DKWM" + struct.pack("<II", 0, 1)
def sender():
    try:
        # The first part alone asks for more than 4 MiB of replies. When
        # the client doesn't read, deckwm then takes no more, and the
        # second part doesn't fit in the socket buffers.
        s.sendall(req * 20000)
        time.sleep(0.5)
        s.sendall(req * (n - 20000))
        if mode == "shut":
            s.shutdown(socket.SHUT_WR)
    except OSError:
        pass
r = threading.Thread(target=reader, daemon=True)
w = threading.Thread(target=sender, daemon=True)
if mode == "read":
    r.start()
w.start()
blocked = False
if mode != "read":
    time.sleep(2)
    # Still sending: deckwm stopped taking requests.
    blocked = w.is_alive()
    r.start()
def count():
    replies, off = 0, 0
    while off + 12 <= len(got):
        off += 12 + struct.unpack_from("<I", got, off + 4)[0]
        if off > len(got):
            break
        replies += 1
    return replies
w.join(30)
if mode == "shut":
    r.join(30)  # deckwm closes once it has sent everything
else:
    deadline = time.time() + 30
    while count() < n and time.time() < deadline:
        time.sleep(0.1)
print(count(), int(blocked)) if mode == "late" else print(count())
EOF
}
expect_eq "$(pipelined read)" 100000 "a reading client gets every pipelined reply"
pipelined late >"$DECKWM_TEST_TMP/late" &
late=$!
sleep 1
$DECKWM_MSG -q get_version || fail "deckwm unresponsive while a client doesn't read"
wait "$late"
expect_eq "$(cat "$DECKWM_TEST_TMP/late")" "100000 1" "a stuck client is held back, then gets every reply"
expect_eq "$(pipelined shut)" 100000 "replies still sent after the client shut down writing"
$DECKWM_MSG -q get_version || fail "deckwm unresponsive after pipelined clients"

kill "$a_PID"
stop_wm
[ ! -e "$sock" ] || fail "socket not removed on exit"
