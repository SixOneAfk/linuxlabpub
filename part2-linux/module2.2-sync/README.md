# Module 2.2 - synchronising threads of two processes

`deposit` and `withdraw` each run several threads that do read-modify-write on the same
file (`/tmp/oslab_account.dat`). The default lock is a robust, process-shared
`pthread_mutex_t` in POSIX shared memory; `-l sem|flock|fcntl|none` switches to the
alternatives for comparison. `account_ctl verify` checks the operation journal and
reports whether a race happened.

Why the robust mutex, the crash test and all logs: [report_2_2.pdf](../../reports/report_2_2.pdf).

```sh
make
./run_demo.sh     # race without a lock -> mutex -> owner crash
./test.sh         # 18 checks

./account_ctl init 1000
./deposit -t 4 -n 10 & ./withdraw -t 4 -n 10
./account_ctl verify
```

Options: `-t` threads, `-n` ops per thread, `-l` lock type, `-d` delay in the critical
section (us), `-k N` simulated crash, `-q` quiet.
