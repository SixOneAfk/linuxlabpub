#!/bin/sh
# tests for 2.2, run by CI or by hand
set -u
cd "$(dirname "$0")"
make -s || exit 1

PASS=0
FAIL=0
ok()  { PASS=$((PASS + 1)); echo "  ok   $1"; }
bad() { FAIL=$((FAIL + 1)); echo "  FAIL $1"; }
D=$(mktemp)
W=$(mktemp)
V=$(mktemp)

# run LOCK ARGS...: deposit and withdraw at the same time, then verify
run() {
    lk=$1
    shift
    ./account_ctl init 100000 >/dev/null
    ./deposit -q -l "$lk" "$@" >"$D" 2>&1 &
    dp=$!
    ./withdraw -q -l "$lk" "$@" >"$W" 2>&1
    WRC=$?
    wait $dp
    DRC=$?
    ./account_ctl verify >"$V" 2>&1
    VRC=$?
}

echo "[1] each lock type: 2 processes x 4 threads x 100 ops, 200 us delay"
for lk in mutex sem flock; do
    run $lk -t 4 -n 100 -d 200
    [ $VRC -eq 0 ] && [ $DRC -eq 0 ] && [ $WRC -eq 0 ] && ok "$lk: no races, balance adds up" || bad "$lk: $(grep -E 'RACE|MORE|LESS' "$V" | head -2)"
done

echo "[2] without locking the race is detected"
run none -t 4 -n 100 -d 200
[ $VRC -eq 1 ] && ok "none: $(grep -o 'chain breaks.*' "$V" | head -1)" || bad "none: race not detected"

echo "[3] fcntl locks belong to the process - threads of ONE process are not excluded"
run fcntl -t 4 -n 100 -d 200
[ $VRC -eq 1 ] && ok "fcntl: race between threads of the same process - $(grep -o 'chain breaks.*' "$V" | head -1)" || bad "fcntl: no race showed up"
run fcntl -t 1 -n 200 -d 200
[ $VRC -eq 0 ] && ok "fcntl with 1 thread per process is fine (cross-process part works)" || bad "fcntl 1 thread"

echo "[4] stress: 2 processes x 16 threads x 500 ops, no delay (mutex)"
run mutex -t 16 -n 500 -d 0
[ $VRC -eq 0 ] && ok "16000 ops, no races" || bad "stress: $(grep RACE "$V")"
grep -q "total locks by all processes 16000" "$D" "$W" && ok "lock counter in shm = 16000" || bad "lock counter: $(grep -h 'total locks' "$D" "$W")"

echo "[5] owner crash (SIGKILL inside the critical section)"
crash() {
    lk=$1
    ./account_ctl init 5000 >/dev/null
    ./deposit -l "$lk" -t 2 -n 20 -d 2000 >"$D" 2>&1 &
    dp=$!
    ./withdraw -l "$lk" -t 2 -n 6 -d 2000 -k 2 >"$W" 2>&1
    WRC=$?
    wait $dp
    DRC=$?
    ./account_ctl verify >"$V" 2>&1
    VRC=$?
}
crash mutex
[ $WRC -eq 137 ] && ok "mutex: withdraw killed by SIGKILL (code 137)" || bad "mutex: withdraw code $WRC"
grep -q "EOWNERDEAD" "$D" && ok "mutex: deposit got EOWNERDEAD and recovered the mutex" || bad "mutex: no EOWNERDEAD"
[ $DRC -eq 0 ] && [ $VRC -eq 0 ] && ok "mutex: deposit finished, data is consistent" || bad "mutex: DRC=$DRC VRC=$VRC"

crash sem
grep -q "sem_timedwait" "$D" && [ $DRC -ne 0 ] && ok "sem: semaphore stuck forever - deposit gave up on timeout" || bad "sem: DRC=$DRC"
./account_ctl show | grep -q "value 0" && ok "sem: semaphore value stayed 0" || bad "sem: value"

crash flock
[ $DRC -eq 0 ] && [ $VRC -eq 0 ] && ok "flock: kernel dropped the lock when the process died, deposit finished" || bad "flock: DRC=$DRC VRC=$VRC"
grep -q "EOWNERDEAD" "$D" && bad "flock: unexpected notification" || ok "flock: but nobody found out about the crash"

echo "[6] logging"
./account_ctl init 1000 >/dev/null
./deposit -t 3 -n 5 >"$D" 2>&1 &
./withdraw -t 3 -n 5 >"$W" 2>&1
wait
TIDS=$(grep -ho 'thread started: TID=[0-9]*' "$D" "$W" | sort -u | wc -l)
[ "$TIDS" -eq 6 ] && ok "6 distinct worker TIDs" || bad "TID: $TIDS"
L=$(grep -hc 'lock ACQUIRED' "$D" "$W" | paste -sd+ | bc)
U=$(grep -hc 'releasing the lock' "$D" "$W" | paste -sd+ | bc)
[ "$L" -eq 30 ] && [ "$U" -eq 30 ] && ok "as many locks as unlocks: $L / $U" || bad "locks $L, unlocks $U"
grep -q 'mutex busy (held by pid=' "$D" "$W" && ok "log shows which pid/tid holds the mutex" || bad "no owner in the log"

echo "[7] throughput (2 x 4 threads x 2000 ops, no delay)"
for lk in mutex sem flock; do
    ./account_ctl init 1000000 >/dev/null
    S=$(date +%s%N)
    ./deposit -q -l $lk -t 4 -n 2000 -d 0 >/dev/null & ./withdraw -q -l $lk -t 4 -n 2000 -d 0 >/dev/null
    wait
    MS=$(( ($(date +%s%N) - S) / 1000000 ))
    ./account_ctl verify >/dev/null && echo "    $lk: 16000 ops in $MS ms (~$((16000 * 1000 / (MS + 1))) ops/s)" || bad "$lk perf: race"
done

./account_ctl clean >/dev/null
rm -f "$D" "$W" "$V"
echo
echo "Total: $PASS passed, $FAIL failed"
[ $FAIL -eq 0 ]
