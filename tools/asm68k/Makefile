CC      ?= cc
CFLAGS  ?= -O2 -std=c11 -Wall -Wextra -Wno-unused-parameter -Iinclude
SRC     := $(wildcard src/*.c)
OBJ     := $(patsubst src/%.c,build/%.o,$(SRC))
TESTSRC := $(wildcard tests/test_*.c)
TESTBIN := $(patsubst tests/%.c,build/%,$(TESTSRC))

EMU_DIR := ../..

all: build/asm68k

build/asm68k: $(filter-out build/main.o,$(OBJ)) build/main.o
	$(CC) $(CFLAGS) -o $@ $^

build/%.o: src/%.c | build
	$(CC) $(CFLAGS) -c -o $@ $<

$(OBJ): include/asm68k.h include/o68.h src/internal.h

build:
	mkdir -p build

# unit tests link against all assembler objects except main.o
build/test_%: tests/test_%.c $(filter-out build/main.o,$(OBJ)) | build
	$(CC) $(CFLAGS) -o $@ $^

test: $(filter-out build/test_emulator%,$(TESTBIN))
	@for t in $(filter-out build/test_emulator%,$(TESTBIN)); do \
		echo "== $$t"; ./$$t || exit 1; \
	done

# --- emulator integration: assemble the demos, run them on the ST emulator ---
$(EMU_DIR)/build/st-emu:
	$(MAKE) -C $(EMU_DIR)

build/vbl_demo.bin: examples/vbl_demo.s build/asm68k
	./build/asm68k -o $@ -l build/vbl_demo.lst $<

build/vbl_count.bin: examples/vbl_count.s build/asm68k
	./build/asm68k -o $@ -l build/vbl_count.lst $<

build/selftest.bin: examples/selftest.s build/asm68k
	./build/asm68k -O -o $@ -l build/selftest.lst $<

EMU_OBJS := $(filter-out $(EMU_DIR)/build/main.o,$(wildcard $(EMU_DIR)/build/*.o))

build/test_emulator: tests/test_emulator.c build/vbl_demo.bin $(EMU_DIR)/build/st-emu
	$(CC) $(CFLAGS) -I$(EMU_DIR)/include -o $@ tests/test_emulator.c $(EMU_OBJS)

build/test_emulator_vbl: tests/test_emulator_vbl.c build/vbl_count.bin $(EMU_DIR)/build/st-emu
	$(CC) $(CFLAGS) -I$(EMU_DIR)/include -o $@ tests/test_emulator_vbl.c $(EMU_OBJS)

build/test_emulator_selftest: tests/test_emulator_selftest.c build/selftest.bin $(EMU_DIR)/build/st-emu
	$(CC) $(CFLAGS) -I$(EMU_DIR)/include -o $@ tests/test_emulator_selftest.c $(EMU_OBJS)

integration: build/test_emulator build/test_emulator_vbl build/test_emulator_selftest
	./build/test_emulator
	./build/test_emulator_vbl
	./build/test_emulator_selftest

clean:
	rm -rf build

.PHONY: all test integration clean
