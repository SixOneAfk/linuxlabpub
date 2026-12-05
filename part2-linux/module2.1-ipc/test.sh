#!/bin/sh
# Автотесты модуля 2.1 (запускаются в CI и вручную: ./test.sh)
set -u
cd "$(dirname "$0")"
make -s

SOCK=/tmp/oslab_ipc_test.sock
PASS=0
FAIL=0
ok()   { PASS=$((PASS + 1)); echo "  ✓ $1"; }
bad()  { FAIL=$((FAIL + 1)); echo "  ✗ $1"; }
LOG=$(mktemp)

echo "[1] клиент без сервера должен завершиться с ошибкой"
rm -f "$SOCK"
if ./ipc_client -s "$SOCK" -w 1 1 2 3 >"$LOG" 2>&1; then bad "клиент вернул 0"; else ok "код выхода ≠ 0"; fi

echo "[2] режим одного клиента (-1): результат верен, сервер завершается сам"
./ipc_server -s "$SOCK" -1 >/dev/null &
SRV=$!
./ipc_client -s "$SOCK" -t "Ёлка ёж" -10 20 -30 40 >"$LOG" 2>&1
grep -q "сумма            : 20" "$LOG" && ok "сумма 20" || bad "сумма"
grep -q "мин / макс       : -30 / 40" "$LOG" && ok "отрицательные числа из argv" || bad "мин/макс"
grep -q "ЁЛКА ЁЖ" "$LOG" && ok "UTF-8: верхний регистр кириллицы" || bad "верхний регистр"
grep -q "символов / слов  : 7 / 2" "$LOG" && ok "символы считаются, а не байты" || bad "символы/слова"
wait $SRV && ok "сервер завершился с кодом 0" || bad "код сервера"
[ ! -e "$SOCK" ] && ok "файл сокета удалён" || bad "файл сокета остался"

echo "[3] некорректный UTF-8 → сообщение MSG_ERROR"
./ipc_server -s "$SOCK" -1 >/dev/null &
SRV=$!
if ./ipc_client -s "$SOCK" -t "$(printf 'bad \377\376')" 1 >"$LOG" 2>&1; then
    bad "клиент вернул 0"
else
    grep -q "сервер вернул ошибку: текст не в кодировке UTF-8" "$LOG" && ok "ошибка доставлена клиенту" || bad "нет текста ошибки"
fi
wait $SRV

echo "[4] мусор вместо протокола: обработчик отклоняет, сервер живёт дальше"
./ipc_server -s "$SOCK" >"$LOG" 2>&1 &
SRV=$!
sleep 0.3
python3 -c "
import socket; s=socket.socket(socket.AF_UNIX); s.connect('$SOCK')
s.sendall(b'GET / HTTP/1.1\r\n\r\n'); s.close()"
sleep 0.3
grep -q "неверный заголовок: magic=0x20544547" "$LOG" && ok "неверный magic распознан" || bad "magic"
./ipc_client -s "$SOCK" 7 >/dev/null 2>&1 && ok "после мусора сервер обслуживает клиентов" || bad "сервер не отвечает"

echo "[5] второй сервер на том же сокете отказывается запускаться"
if ./ipc_server -s "$SOCK" >"$LOG.2" 2>&1; then bad "второй сервер запустился"; else
    grep -q "уже работает другой сервер" "$LOG.2" && ok "второй сервер отказался" || bad "нет сообщения"
fi
kill -TERM $SRV
wait $SRV
grep -q "waitpid(): обработчик" "$LOG" && ok "завершённые обработчики собраны waitpid (без зомби)" || bad "waitpid"

echo "[6] старый файл сокета после аварии удаляется автоматически"
python3 -c "import socket; s=socket.socket(socket.AF_UNIX); s.bind('$SOCK')"   # файл без сервера
./ipc_server -s "$SOCK" -1 >"$LOG" 2>&1 &
SRV=$!
./ipc_client -s "$SOCK" 1 >/dev/null 2>&1
wait $SRV
grep -q "найден старый файл сокета без сервера" "$LOG" && ok "старый сокет удалён и создан заново" || bad "старый сокет"

echo "[7] 50 клиентов одновременно, задержка 200 мс — параллельная обработка"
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
[ $CFAIL -eq 0 ] && ok "все 50 клиентов получили ответ" || bad "$CFAIL клиентов с ошибкой"
[ $MS -lt 3000 ] && ok "за $MS мс (последовательно было бы ≥ 10000 мс)" || bad "слишком долго: $MS мс"
N=$(grep -c "fork() → обработчик" "$LOG")
[ "$N" -eq 50 ] && ok "создано 50 обработчиков" || bad "обработчиков: $N"

rm -f "$LOG" "$LOG.2" "$SOCK"
echo
echo "Итог: пройдено $PASS, ошибок $FAIL"
[ $FAIL -eq 0 ]
