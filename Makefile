CC ?= cc
CPPFLAGS += -D_POSIX_C_SOURCE=200809L
CFLAGS += -std=c11 -Wall -Wextra -Wpedantic -pthread

.PHONY: all clean demo check

all: server client

server: server.o chat_io.o history.o db_pool.o
	$(CC) $(LDFLAGS) -o $@ $^ -pthread -lsqlite3 $(LDLIBS)

client: client.o chat_io.o
	$(CC) $(LDFLAGS) -o $@ $^ -pthread $(LDLIBS)

pool_test: pool_test.o db_pool.o history.o
	$(CC) $(LDFLAGS) -o $@ $^ -pthread -lsqlite3 $(LDLIBS)

server.o client.o chat_io.o history.o pool_test.o: chat_io.h
server.o history.o db_pool.o pool_test.o: db_pool.h
server.o history.o pool_test.o: history.h

check: pool_test
	./pool_test

demo: all
	sh demo.sh

clean:
	$(RM) server client pool_test server.o client.o chat_io.o history.o db_pool.o pool_test.o
