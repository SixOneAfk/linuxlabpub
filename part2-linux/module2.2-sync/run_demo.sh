#!/bin/sh
# part 1: no locking -> verify finds a race
# part 2: robust mutex in shm, full log
# part 3: withdraw dies (SIGKILL) while holding the mutex, deposit
#         gets EOWNERDEAD and carries on
cd "$(dirname "$0")"
[ -x deposit ] && [ -x withdraw ] && [ -x account_ctl ] || make -s || exit 1

echo
echo "################ PART 1: NO LOCKING (-l none) ################"
./account_ctl init 1000
./deposit -l none -t 3 -n 5 -d 500 -q &
./withdraw -l none -t 3 -n 5 -d 500 -q
wait
./account_ctl verify

echo
echo "################ PART 2: ROBUST MUTEX IN SHM (-l mutex) ################"
./account_ctl init 1000
./deposit -l mutex -t 3 -n 3 -d 500 &
./withdraw -l mutex -t 3 -n 3 -d 500
wait
./account_ctl verify
./account_ctl show

echo
echo "################ PART 3: MUTEX OWNER CRASHES ################"
./account_ctl init 1000
./deposit -l mutex -t 2 -n 8 -d 2000 -q &
./withdraw -l mutex -t 2 -n 5 -d 2000 -k 2
echo "(withdraw exited with code $? - 137 means killed by SIGKILL)"
wait
./account_ctl verify
./account_ctl show
./account_ctl clean
