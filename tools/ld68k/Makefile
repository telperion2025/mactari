CC      ?= cc
CFLAGS  ?= -O2 -std=c11 -Wall -Wextra -Wno-unused-parameter -I../asm68k/include

ASM68K_DIR := ../asm68k
EMU_DIR    := ../..
EMU_OBJS   := $(filter-out $(EMU_DIR)/build/main.o,$(wildcard $(EMU_DIR)/build/*.o))

all: build/ld68k

build/ld68k: src/main.c $(ASM68K_DIR)/src/image.c $(ASM68K_DIR)/include/o68.h $(ASM68K_DIR)/include/asm68k.h | build
	$(CC) $(CFLAGS) -o $@ src/main.c $(ASM68K_DIR)/src/image.c

build:
	mkdir -p build

# --- examples: two modules assembled with asm68k -c, linked, run on the emulator ---
$(ASM68K_DIR)/build/asm68k:
	$(MAKE) -C $(ASM68K_DIR)

$(EMU_DIR)/build/st-emu:
	$(MAKE) -C $(EMU_DIR)

build/mod_main.o68: examples/mod_main.s $(ASM68K_DIR)/build/asm68k | build
	$(ASM68K_DIR)/build/asm68k -c -o $@ -l build/mod_main.lst $<

build/mod_video.o68: examples/mod_video.s $(ASM68K_DIR)/build/asm68k | build
	$(ASM68K_DIR)/build/asm68k -c -o $@ -l build/mod_video.lst $<

build/linked_demo.bin: build/mod_main.o68 build/mod_video.o68 build/ld68k
	./build/ld68k -o $@ build/mod_main.o68 build/mod_video.o68

build/linked_demo.prg: build/mod_main.o68 build/mod_video.o68 build/ld68k
	./build/ld68k --prg -o $@ build/mod_main.o68 build/mod_video.o68

build/test_link: tests/test_link.c build/linked_demo.bin $(EMU_DIR)/build/st-emu
	$(CC) $(CFLAGS) -I$(EMU_DIR)/include -o $@ tests/test_link.c $(EMU_OBJS)

test: build/ld68k
	./build/ld68k 2>&1 | head -1 || true

integration: build/test_link build/linked_demo.prg
	./build/test_link

clean:
	rm -rf build

.PHONY: all test integration clean
