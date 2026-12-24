# SPDX-License-Identifier: GPL-2.0-only OR MIT
CC ?= gcc
CXX ?= g++
# every x86 CPU with AVX2, which is needed
ARCH = -march=x86-64-v3 -mtune=skylake
CFLAGS = -O2 $(ARCH) -Wall -Wextra -Wno-psabi
SAN = -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all

SRC = src/compress.c src/decompress.c src/tables.c
DEP = $(SRC) src/format.h src/match.h src/tandem.h

all: build/libtandem.a build/bench

build/%.o: src/%.c $(DEP)
	@mkdir -p build
	$(CC) $(CFLAGS) -c $< -o $@

build/libtandem.a: build/compress.o build/decompress.o build/tables.o
	$(AR) rcs $@ $^

build/bench: tools/bench.c build/libtandem.a
	$(CC) $(CFLAGS) $^ -o $@

build/train: tools/train.cpp $(DEP)
	@mkdir -p build
	$(CXX) $(CFLAGS) -pthread $< -o $@

build/roundtrip: test/roundtrip.c test/pages.h build/libtandem.a
	$(CC) $(CFLAGS) test/roundtrip.c build/libtandem.a -o $@

build/roundtrip-avx2: test/roundtrip.c test/pages.h $(DEP)
	@mkdir -p build
	$(CC) -O3 -mavx2 -Wall -Wextra -Wno-psabi test/roundtrip.c $(SRC) -o $@

build/roundtrip-san: test/roundtrip.c test/pages.h $(DEP)
	@mkdir -p build
	$(CC) $(CFLAGS) $(SAN) test/roundtrip.c $(SRC) -o $@

build/fuzz: test/fuzz.c test/pages.h $(DEP)
	@mkdir -p build
	$(CC) $(CFLAGS) $(SAN) test/fuzz.c $(SRC) -o $@

build/race: test/race.c test/pages.h $(DEP)
	@mkdir -p build
	$(CC) $(CFLAGS) $(SAN) -pthread test/race.c $(SRC) -o $@

build/change: test/change.c test/pages.h $(DEP)
	@mkdir -p build
	$(CC) $(CFLAGS) $(SAN) test/change.c -o $@

# round trips, the same blocks from other compiler flags, damaged blocks,
# and pages and blocks that change meanwhile
test: build/roundtrip build/roundtrip-avx2 build/roundtrip-san build/fuzz build/race build/change
	build/roundtrip > build/a
	build/roundtrip-avx2 > build/b
	build/roundtrip-san > build/c
	cmp build/a build/b
	cmp build/a build/c
	cat build/a
	build/fuzz 1 10
	build/race 5
	build/change 5

clean:
	rm -rf build

.PHONY: all test clean
