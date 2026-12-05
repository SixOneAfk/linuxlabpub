#!/bin/sh
# start the server with a 500 ms delay, then three clients at once.
# Since every client gets its own forked worker they finish in ~0.5 s,
# not 1.5 s. Then stop the server with SIGTERM.
set -eu
cd "$(dirname "$0")"

SOCK=/tmp/oslab_ipc_demo.sock

[ -x ipc_server ] && [ -x ipc_client ] || make -s

echo "=== запуск сервера ==="
./ipc_server -s "$SOCK" -d 500 &
SERVER=$!

echo "=== запуск трёх клиентов одновременно ==="
START=$(date +%s%N)
./ipc_client -s "$SOCK" -t "мама мыла раму" 42 -7 15 3 99 &
C1=$!
./ipc_client -s "$SOCK" -t "Hello, IPC world" -n 1000 &
C2=$!
./ipc_client -s "$SOCK" -t "Повтор запроса в одном соединении" -r 2 5 4 3 2 1 &
C3=$!

FAIL=0
wait $C1 || FAIL=1
wait $C2 || FAIL=1
wait $C3 || FAIL=1
END=$(date +%s%N)
echo "=== все клиенты завершились за $(( (END - START) / 1000000 )) мс ==="

kill -TERM $SERVER
wait $SERVER || FAIL=1
[ ! -e "$SOCK" ] && echo "=== файл сокета удалён сервером ==="
exit $FAIL
