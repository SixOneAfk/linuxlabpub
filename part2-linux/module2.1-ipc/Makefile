# Модуль 2.1 — IPC через UNIX domain sockets
CC      ?= gcc
CFLAGS  ?= -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror
LDFLAGS ?=

all: ipc_server ipc_client

ipc_server: ipc_server.c common.c common.h
	$(CC) $(CFLAGS) -o $@ ipc_server.c common.c $(LDFLAGS)

ipc_client: ipc_client.c common.c common.h
	$(CC) $(CFLAGS) -o $@ ipc_client.c common.c $(LDFLAGS)

demo: all
	./run_demo.sh

clean:
	rm -f ipc_server ipc_client

.PHONY: all demo clean
