# Plain Makefile for Linux / Termux / macOS. CMake is the primary build.
#   make && make test
CC      ?= cc
CFLAGS  ?= -O2 -g
CFLAGS  += -std=gnu11 -Wall -Wextra -Wno-unused-result -Isrc -Isrc/platform -Ithird_party
LDLIBS  += -lcurl -lsqlite3 -lpthread

CORE := $(filter-out src/main.c,$(wildcard src/*.c)) $(wildcard src/platform/*.c) $(wildcard third_party/*.c)
OBJ  := $(CORE:.c=.o)

all: ember ember_tests

ember: src/main.o $(OBJ)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS) $(LDLIBS)

ember_tests: tests/test_unit.o $(OBJ)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS) $(LDLIBS)

test: ember ember_tests
	./ember_tests
	python3 tests/integration.py ./ember

asan:
	$(MAKE) clean
	$(MAKE) CFLAGS="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer" LDFLAGS="-fsanitize=address,undefined" test

clean:
	rm -f ember ember_tests src/*.o src/platform/*.o third_party/*.o tests/*.o

.PHONY: all test asan clean
