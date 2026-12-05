#!/bin/sh
# tests for 2.1, run by CI or by hand
set -u
cd "$(dirname "$0")"
make -s

SOCK=/tmp/oslab_ipc_test.sock
PASS=0
FAIL=0
ok()  { PASS=$((PASS + 1)); echo "  ok   $1"; }
bad() { FAIL=$((FAIL + 1)); echo "  FAIL $1"; }
LOG=$(mktemp)

echo "[1] client without a server must fail"
rm -f "$SOCK"
if ./ipc_client -s "$SOCK" -w 1 1 2 3 >"$LOG" 2>&1; then bad "client returned 0"; else ok "non-zero exit code"; fi

echo "[2] single client mode (-1): correct result, server exits by itself"
./ipc_server -s "$SOCK" -1 >/dev/null &
SRV=$!
./ipc_client -s "$SOCK" -t "ñandú élan" -10 20 -30 40 >"$LOG" 2>&1
grep -q "sum              : 20" "$LOG" && ok "sum is 20" || bad "sum"
grep -q "min / max        : -30 / 40" "$LOG" && ok "negative numbers from argv" || bad "min/max"
grep -q "ÑANDÚ ÉLAN" "$LOG" && ok "UTF-8 uppercase of non-ASCII letters" || bad "uppercase"
grep -q "chars / words    : 10 / 2" "$LOG" && ok "counts characters, not bytes" || bad "chars/words"
wait $SRV && ok "server exited with 0" || bad "server exit code"
[ ! -e "$SOCK" ] && ok "socket file removed" || bad "socket file left behind"

echo "[3] invalid UTF-8 -> MSG_ERROR"
./ipc_server -s "$SOCK" -1 >/dev/null &
SRV=$!
if ./ipc_client -s "$SOCK" -t "$(printf 'bad \377\376')" 1 >"$LOG" 2>&1; then
    bad "client returned 0"
else
    grep -q "server returned an error: text is not valid UTF-8" "$LOG" && ok "error reached the client" || bad "no error text"
fi
wait $SRV

echo "[4] garbage instead of the protocol: worker rejects it, server keeps going"
./ipc_server -s "$SOCK" >"$LOG" 2>&1 &
SRV=$!
sleep 0.3
python3 -c "
import socket; s=socket.socket(socket.AF_UNIX); s.connect('$SOCK')
s.sendall(b'GET / HTTP/1.1\r\n\r\n'); s.close()"
sleep 0.3
grep -q "bad header: magic=0x20544547" "$LOG" && ok "bad magic detected" || bad "magic"
./ipc_client -s "$SOCK" 7 >/dev/null 2>&1 && ok "server still serves clients" || bad "server not responding"

echo "[5] second server on the same socket refuses to start"
if ./ipc_server -s "$SOCK" >"$LOG.2" 2>&1; then bad "second server started"; else
    grep -q "another server is already running" "$LOG.2" && ok "second server refused" || bad "no message"
fi
kill -TERM $SRV
wait $SRV
grep -q "waitpid(): worker" "$LOG" && ok "finished workers reaped with waitpid (no zombies)" || bad "waitpid"

echo "[6] stale socket file after a crash is cleaned up"
python3 -c "import socket; s=socket.socket(socket.AF_UNIX); s.bind('$SOCK')"   # file, no server
./ipc_server -s "$SOCK" -1 >"$LOG" 2>&1 &
SRV=$!
./ipc_client -s "$SOCK" 1 >/dev/null 2>&1
wait $SRV
grep -q "found a stale socket file" "$LOG" && ok "stale socket removed and recreated" || bad "stale socket"

echo "[7] 50 clients at once, 200 ms delay - parallel processing"
./ipc_server -s "$SOCK" -d 200 >"$LOG" 2>&1 &
SRV=$!
START=$(date +%s%N)
PIDS=""
i=0
while [ $i -lt 50 ]; do ./ipc_client -s "$SOCK" -n 100 >/dev/null 2>&1 & PIDS="$PIDS $!"; i=$((i + 1)); done
CFAIL=0
for p in $PIDS; do wait "$p" || CFAIL=$((CFAIL + 1)); done
MS=$(( ($(date +%s%N) - START) / 1000000 ))
kill -TERM $SRV
wait $SRV
[ $CFAIL -eq 0 ] && ok "all 50 clients got a reply" || bad "$CFAIL clients failed"
[ $MS -lt 3000 ] && ok "took $MS ms (sequentially it would be >= 10000 ms)" || bad "too slow: $MS ms"
N=$(grep -c "fork() -> worker" "$LOG")
[ "$N" -eq 50 ] && ok "50 workers forked" || bad "workers: $N"

rm -f "$LOG" "$LOG.2" "$SOCK"
echo
echo "Total: $PASS passed, $FAIL failed"
[ $FAIL -eq 0 ]
