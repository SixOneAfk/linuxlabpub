#!/bin/sh
# Автотесты модуля 2.2 (запускаются в CI и вручную: ./test.sh)
set -u
cd "$(dirname "$0")"
make -s || exit 1

PASS=0
FAIL=0
ok()  { PASS=$((PASS + 1)); echo "  ✓ $1"; }
bad() { FAIL=$((FAIL + 1)); echo "  ✗ $1"; }
D=$(mktemp)
W=$(mktemp)
V=$(mktemp)

# run LOCK EXTRA_ARGS...: deposit и withdraw одновременно, потом verify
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

echo "[1] каждый примитив: 2 процесса × 4 потока × 100 операций, задержка 200 мкс"
for lk in mutex sem flock; do
    run $lk -t 4 -n 100 -d 200
    [ $VRC -eq 0 ] && [ $DRC -eq 0 ] && [ $WRC -eq 0 ] && ok "$lk: гонок нет, баланс сошёлся" || bad "$lk: $(grep -E 'ГОНК|больше|меньше' "$V" | head -2)"
done

echo "[2] без синхронизации гонка обнаруживается"
run none -t 4 -n 100 -d 200
[ $VRC -eq 1 ] && ok "none: $(grep -o 'разрывов цепочки.*' "$V" | head -1)" || bad "none: гонка не обнаружена"

echo "[3] fcntl-блокировка принадлежит процессу — потоки ОДНОГО процесса не исключаются"
run fcntl -t 4 -n 100 -d 200
[ $VRC -eq 1 ] && ok "fcntl: гонка между потоками одного процесса — $(grep -o 'разрывов цепочки.*' "$V" | head -1)" || bad "fcntl: гонка не проявилась"
run fcntl -t 1 -n 200 -d 200
[ $VRC -eq 0 ] && ok "fcntl с 1 потоком на процесс — корректно (межпроцессная часть работает)" || bad "fcntl 1 поток"

echo "[4] стресс: 2 процесса × 16 потоков × 500 операций без задержки (mutex)"
run mutex -t 16 -n 500 -d 0
[ $VRC -eq 0 ] && ok "16000 операций, гонок нет" || bad "стресс: $(grep ГОНК "$V")"
grep -q "всего захватов всеми процессами 16000" "$D" "$W" && ok "счётчик захватов в shm = 16000" || bad "счётчик захватов: $(grep -h 'всего захватов' "$D" "$W")"

echo "[5] авария владельца (SIGKILL внутри критической секции)"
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
[ $WRC -eq 137 ] && ok "mutex: withdraw убит SIGKILL (код 137)" || bad "mutex: код withdraw $WRC"
grep -q "EOWNERDEAD" "$D" && ok "mutex: deposit получил EOWNERDEAD и восстановил мьютекс" || bad "mutex: нет EOWNERDEAD"
[ $DRC -eq 0 ] && [ $VRC -eq 0 ] && ok "mutex: deposit доработал, данные согласованы" || bad "mutex: DRC=$DRC VRC=$VRC"

crash sem
grep -q "sem_timedwait" "$D" && [ $DRC -ne 0 ] && ok "sem: семафор «завис» навсегда — deposit вышел по тайм-ауту" || bad "sem: DRC=$DRC"
./account_ctl show | grep -q "значение 0" && ok "sem: значение семафора осталось 0" || bad "sem: значение"

crash flock
[ $DRC -eq 0 ] && [ $VRC -eq 0 ] && ok "flock: ядро сняло блокировку при смерти процесса, deposit доработал" || bad "flock: DRC=$DRC VRC=$VRC"
grep -q "EOWNERDEAD" "$D" && bad "flock: неожиданное уведомление" || ok "flock: но об аварии никто не узнал (нет уведомления)"

echo "[6] телеметрия"
./account_ctl init 1000 >/dev/null
./deposit -t 3 -n 5 >"$D" 2>&1 &
./withdraw -t 3 -n 5 >"$W" 2>&1
wait
TIDS=$(grep -ho 'поток запущен: TID=[0-9]*' "$D" "$W" | sort -u | wc -l)
[ "$TIDS" -eq 6 ] && ok "6 разных TID рабочих потоков" || bad "TID: $TIDS"
L=$(grep -hc 'ЗАХВАЧЕНА' "$D" "$W" | paste -sd+ | bc)
U=$(grep -hc 'освобождаю блокировку' "$D" "$W" | paste -sd+ | bc)
[ "$L" -eq 30 ] && [ "$U" -eq 30 ] && ok "захватов и освобождений поровну: $L / $U" || bad "захватов $L, освобождений $U"
grep -q 'мьютекс занят (держит pid=' "$D" "$W" && ok "в логе видно, какой pid/tid держит мьютекс" || bad "нет владельца в логе"

echo "[7] производительность (2 × 4 потока × 2000 операций, без задержки)"
for lk in mutex sem flock; do
    ./account_ctl init 1000000 >/dev/null
    S=$(date +%s%N)
    ./deposit -q -l $lk -t 4 -n 2000 -d 0 >/dev/null & ./withdraw -q -l $lk -t 4 -n 2000 -d 0 >/dev/null
    wait
    MS=$(( ($(date +%s%N) - S) / 1000000 ))
    ./account_ctl verify >/dev/null && echo "    $lk: 16000 операций за $MS мс (~$((16000 * 1000 / (MS + 1))) оп/с)" || bad "$lk perf: гонка"
done

./account_ctl clean >/dev/null
rm -f "$D" "$W" "$V"
echo
echo "Итог: пройдено $PASS, ошибок $FAIL"
[ $FAIL -eq 0 ]
