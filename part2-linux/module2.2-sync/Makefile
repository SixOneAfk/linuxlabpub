# Модуль 2.2 — синхронизация потоков разных процессов
CC      ?= gcc
CFLAGS  ?= -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror
LDLIBS  = -pthread -lrt

all: deposit withdraw account_ctl

deposit: deposit.c shared.c shared.h
	$(CC) $(CFLAGS) -pthread -o $@ deposit.c shared.c $(LDLIBS)

withdraw: withdraw.c shared.c shared.h
	$(CC) $(CFLAGS) -pthread -o $@ withdraw.c shared.c $(LDLIBS)

account_ctl: account_ctl.c shared.c shared.h
	$(CC) $(CFLAGS) -pthread -o $@ account_ctl.c shared.c $(LDLIBS)

demo: all
	./run_demo.sh

clean:
	rm -f deposit withdraw account_ctl

.PHONY: all demo clean
