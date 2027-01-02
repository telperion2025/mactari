CC      ?= cc
UNAME_M := $(shell uname -m)

BASEFLAGS := -std=c11 -Wall -Wextra -Wno-unused-parameter -Iinclude

# Apple Silicon (arm64) optimization: aggressive inlining, LTO, and the
# apple-m1 CPU baseline (runs on all Apple Silicon; NEON enabled by default).
ifeq ($(UNAME_M),arm64)
ARCHFLAGS := -O3 -flto -mcpu=apple-m1
LDFLAGS_EXTRA := -fno-semantic-interposition
# On Apple M3/M4 we can tune for the host while keeping the m1 baseline ISA.
CPU_BRAND := $(shell sysctl -n machdep.cpu.brand_string 2>/dev/null)
ifneq (,$(findstring M4,$(CPU_BRAND)))
ARCHFLAGS += -mtune=apple-m4
else ifneq (,$(findstring M3,$(CPU_BRAND)))
ARCHFLAGS += -mtune=apple-m3
else ifneq (,$(findstring M2,$(CPU_BRAND)))
ARCHFLAGS += -mtune=apple-m2
endif
else
ARCHFLAGS := -O3 -flto -march=native
endif

CFLAGS ?= $(BASEFLAGS) $(ARCHFLAGS)

SRC     := $(wildcard src/*.c)
OBJ     := $(patsubst src/%.c,build/%.o,$(SRC))
TESTSRC := $(wildcard tests/*.c)
TESTBIN := $(patsubst tests/%.c,build/%,$(TESTSRC))

all: build/st-emu

build/st-emu: $(OBJ)
	$(CC) $(CFLAGS) $(LDFLAGS_EXTRA) -o $@ $^

build/%.o: src/%.c | build
	$(CC) $(CFLAGS) -c -o $@ $<

build:
	mkdir -p build

build/test_%: tests/test_%.c $(filter-out build/main.o,$(OBJ)) | build
	$(CC) $(CFLAGS) -o $@ $^

test: $(TESTBIN)
	@for t in $(TESTBIN); do echo "== $$t"; ./$$t || exit 1; done

# Demo binaries for tests/test_compat.c, assembled from tools/asm68k/examples.
# -O relaxes branches to .s where they fit; the checked-in tests/demos/*.bin
# are built with it, and CI re-assembles to verify they stay in sync.
DEMOS := bounce sound keys serial

demos: $(addprefix tests/demos/,$(addsuffix .bin,$(DEMOS)))

tests/demos/%.bin: tools/asm68k/examples/%.s
	@mkdir -p tests/demos
	$(MAKE) -C tools/asm68k build/asm68k
	tools/asm68k/build/asm68k -O -o $@ $<

clean:
	rm -rf build

# Optional SDL2 windowed frontend (gui/).  Not part of the default
# build, `make test`, or CI — needs SDL2 development headers on the
# host (pkg-config sdl2, or set SDL_CFLAGS/SDL_LIBS manually).
#   make gui            -> build/st-emu-sdl
#   ./build/st-emu-sdl --rom tos.img --gui
SDL_CFLAGS := $(shell pkg-config --cflags sdl2 2>/dev/null)
SDL_LIBS   := $(shell pkg-config --libs sdl2 2>/dev/null || echo -lSDL2)
GUI_SRC    := $(wildcard gui/*.c)
# GUI objects live in build/gui/ so the tools/*/Makefiles that wildcard
# $(EMU_DIR)/build/*.o never pick them up.
GUI_OBJ    := $(patsubst gui/%.c,build/gui/%.o,$(GUI_SRC))

gui: build/st-emu-sdl

build/st-emu-sdl: $(filter-out build/main.o,$(OBJ)) $(GUI_OBJ) build/gui/main.o
	$(CC) $(CFLAGS) $(LDFLAGS_EXTRA) -o $@ $^ $(SDL_LIBS)

build/gui/main.o: src/main.c | build/gui
	$(CC) $(CFLAGS) -DHAVE_SDL2 -Igui $(SDL_CFLAGS) -c -o $@ $<

build/gui/%.o: gui/%.c | build/gui
	$(CC) $(CFLAGS) -Igui $(SDL_CFLAGS) -c -o $@ $<

build/gui:
	mkdir -p build/gui

.PHONY: all test demos clean gui
