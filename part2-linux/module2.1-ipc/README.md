# Module 2.1 - IPC over UNIX domain sockets

`ipc_server` listens on `/tmp/oslab_ipc.sock` and forks a worker per client.
`ipc_client` sends an array of integers and a string, the worker sends back
sum / min / max / mean / median, the sorted array, and the text uppercased and reversed.
Both log every step with PID / PPID: socket setup, connection, every message with its
bytes in hex, processing, shutdown.

Why sockets and not FIFOs / message queues / shared memory, the protocol and test output:
[report_2_1.pdf](../../reports/report_2_1.pdf).

```sh
make
./run_demo.sh     # server + three clients at once
./test.sh         # 16 checks

./ipc_server -d 1000 &
./ipc_client -t "the quick brown fox" 42 -7 15 3 99
./ipc_client -n 1000 -r 3
```
