#!/bin/sh
# Демонстрация модуля 2.2.
#
#   Часть 1. Без синхронизации (-l none): deposit и withdraw по 3 потока
#            одновременно меняют общий файл — verify находит гонку.
#   Часть 2. То же с робастным мьютексом в разделяемой памяти (-l mutex):
#            подробный лог захватов/освобождений, verify — гонок нет.
#   Часть 3. Авария: withdraw погибает (SIGKILL), удерживая мьютекс;
#            deposit получает EOWNERDEAD, восстанавливает мьютекс и доработает.
cd "$(dirname "$0")"
[ -x deposit ] && [ -x withdraw ] && [ -x account_ctl ] || make -s || exit 1

echo
echo "################ ЧАСТЬ 1: БЕЗ СИНХРОНИЗАЦИИ (-l none) ################"
./account_ctl init 1000
./deposit -l none -t 3 -n 5 -d 500 -q &
./withdraw -l none -t 3 -n 5 -d 500 -q
wait
./account_ctl verify

echo
echo "################ ЧАСТЬ 2: РОБАСТНЫЙ МЬЮТЕКС В SHM (-l mutex) ################"
./account_ctl init 1000
./deposit -l mutex -t 3 -n 3 -d 500 &
./withdraw -l mutex -t 3 -n 3 -d 500
wait
./account_ctl verify
./account_ctl show

echo
echo "################ ЧАСТЬ 3: АВАРИЯ ВЛАДЕЛЬЦА МЬЮТЕКСА ################"
./account_ctl init 1000
./deposit -l mutex -t 2 -n 8 -d 2000 -q &
./withdraw -l mutex -t 2 -n 5 -d 2000 -k 2
echo "(withdraw завершён с кодом $? — 137 = убит SIGKILL)"
wait
./account_ctl verify
./account_ctl show
./account_ctl clean
