LLVM_CONFIG ?= llvm-config
CC = clang
CFLAGS = -std=gnu17 -O2 -g -Wall -Wextra $(shell $(LLVM_CONFIG) --cflags | sed 's/-DNDEBUG//')
LDLIBS = $(shell $(LLVM_CONFIG) --ldflags --libs)
SRC = $(wildcard src/*.c)

all: build/denic build/runtime.bc build/game.o

build/denic: $(SRC) src/denic.h runtime/color.h
	@mkdir -p build
	$(CC) $(CFLAGS) $(SRC) -o $@ $(LDLIBS)

# Frame pointers: rt.c uses setjmp, which hides rbp from the garbage collector.
build/runtime.bc: $(wildcard runtime/*.c) runtime/rt.h runtime/color.h
	@mkdir -p build
	$(CC) -std=gnu17 -O2 -fPIC -fno-omit-frame-pointer -Wall -Wextra -emit-llvm -c runtime/all.c -o $@

# Only needed for games. Without raylib everything else still works.
build/game.o: runtime/game.c runtime/color.h
	@mkdir -p build
	$(CC) -std=gnu17 -O2 -fPIC -Wall -Wextra -I/usr/local/include -c $< -o $@ || echo "raylib not found: games are disabled"

test: all
	tests/run.sh

clean:
	rm -rf build

.PHONY: all test clean
