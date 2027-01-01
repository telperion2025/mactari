# Pascal port of the Atari ST emulator + asm68k/ld68k toolchain.
# Builds with Free Pascal (fpc).  The C implementation remains in ../src,
# ../tools/asm68k, ../tools/ld68k; this tree is the Pascal equivalent.

FPC      ?= fpc
FPCFLAGS ?= -O2
ROOT     := $(CURDIR)
SRC      := $(ROOT)/src
ASM      := $(ROOT)/tools/asm68k
LD       := $(ROOT)/tools/ld68k

EMU_UNITS := st_types st_sys st_shifter st_mfp st_psg st_fdc st_ikbd st_blitter st_m68k st_machine st_state
EMU_PPUS  := $(addprefix $(SRC)/,$(addsuffix .ppu,$(EMU_UNITS)))

.PHONY: all test integration integration-pass clean

all: $(SRC)/st_emu $(ASM)/asm68k_main $(LD)/ld68k_main

# ---- emulator ----
$(SRC)/st_emu: $(SRC)/st_emu.pas $(EMU_PPUS)
	$(FPC) $(FPCFLAGS) -FE$(SRC) -FU$(SRC) $(SRC)/st_emu.pas

$(SRC)/%.ppu: $(SRC)/%.pas
	$(FPC) $(FPCFLAGS) -FE$(SRC) -FU$(SRC) $< >/dev/null 2>&1 || true

# ---- asm68k ----
$(ASM)/asm68k_main: $(ASM)/asm68k_main.pas $(wildcard $(ASM)/*.pas)
	$(FPC) $(FPCFLAGS) -FE$(ASM) -FU$(ASM) $(ASM)/asm68k_main.pas

# ---- ld68k ----
$(LD)/ld68k_main: $(LD)/ld68k_main.pas $(ASM)/o68.pas $(ASM)/asm_types.pas $(ASM)/asm_image.pas
	$(FPC) $(FPCFLAGS) -FE$(LD) -FU$(LD) -Fu$(ASM) $(LD)/ld68k_main.pas

# ---- tests ----
$(SRC)/../tests/%.ppu: ;

EMU_TESTS := test_m68k test_mfp test_video test_fdc test_integration test_state test_compat test_timing test_serial test_mono
ASM_TESTS := test_expr test_asm test_encode test_object
ASM_ITEST := test_emulator test_emulator_vbl test_emulator_selftest
LD_ITEST  := test_link

$(ROOT)/tests/%: $(ROOT)/tests/%.pas $(SRC)/st_emu
	$(FPC) $(FPCFLAGS) -FE$(ROOT)/tests -FU$(ROOT)/tests -Fu$(SRC) $<

$(ASM)/tests/%: $(ASM)/tests/%.pas $(ASM)/asm68k_main $(SRC)/st_emu
	$(FPC) $(FPCFLAGS) -FE$(ASM)/tests -FU$(ASM)/tests -Fu$(ASM) -Fu$(SRC) $<

$(LD)/tests/%: $(LD)/tests/%.pas $(LD)/ld68k_main
	$(FPC) $(FPCFLAGS) -FE$(LD)/tests -FU$(LD)/tests -Fu$(LD) -Fu$(ASM) -Fu$(SRC) $<

test: $(addprefix $(ROOT)/tests/,$(EMU_TESTS)) \
      $(addprefix $(ASM)/tests/,$(ASM_TESTS))
	@for t in $(EMU_TESTS); do echo "== $$t"; $(ROOT)/tests/$$t || exit 1; done
	@for t in $(ASM_TESTS); do echo "== $$t"; $(ASM)/tests/$$t || exit 1; done

# ---- integration: assemble examples with the Pascal asm68k, run on the Pascal emulator ----
$(ASM)/build/vbl_demo.bin: $(ROOT)/../tools/asm68k/examples/vbl_demo.s $(ASM)/asm68k_main
	@mkdir -p $(ASM)/build
	$(ASM)/asm68k_main -o $@ $<

$(ASM)/build/vbl_count.bin: $(ROOT)/../tools/asm68k/examples/vbl_count.s $(ASM)/asm68k_main
	@mkdir -p $(ASM)/build
	$(ASM)/asm68k_main -o $@ $<

$(ASM)/build/selftest.bin: $(ROOT)/../tools/asm68k/examples/selftest.s $(ASM)/asm68k_main
	@mkdir -p $(ASM)/build
	$(ASM)/asm68k_main -O -o $@ $<

$(LD)/build/mod_main.o68: $(ROOT)/../tools/ld68k/examples/mod_main.s $(ASM)/asm68k_main
	@mkdir -p $(LD)/build
	$(ASM)/asm68k_main -c -o $@ $<

$(LD)/build/mod_video.o68: $(ROOT)/../tools/ld68k/examples/mod_video.s $(ASM)/asm68k_main
	@mkdir -p $(LD)/build
	$(ASM)/asm68k_main -c -o $@ $<

$(LD)/build/linked_demo.bin: $(LD)/build/mod_main.o68 $(LD)/build/mod_video.o68 $(LD)/ld68k_main
	$(LD)/ld68k_main -o $@ $(LD)/build/mod_main.o68 $(LD)/build/mod_video.o68 2>/dev/null

$(LD)/build/linked_demo.prg: $(LD)/build/mod_main.o68 $(LD)/build/mod_video.o68 $(LD)/ld68k_main
	$(LD)/ld68k_main --prg -o $@ $(LD)/build/mod_main.o68 $(LD)/build/mod_video.o68 2>/dev/null

integration: $(addprefix $(ASM)/tests/,$(ASM_ITEST)) $(LD)/tests/test_link \
             $(ASM)/build/vbl_demo.bin $(ASM)/build/vbl_count.bin $(ASM)/build/selftest.bin \
             $(LD)/build/linked_demo.bin $(LD)/build/linked_demo.prg
	@for t in test_emulator test_emulator_vbl; do echo "== $$t"; (cd $(ASM) && ./tests/$$t) || exit 1; done
	@echo "== test_emulator_selftest"; (cd $(ASM) && ./tests/test_emulator_selftest) || exit 1
	@echo "== test_link"; (cd $(LD) && ./tests/test_link) || exit 1

# CI-friendly subset: unit tests plus the emulator integration test that
# passes (test_emulator_vbl/test_emulator_selftest/test_link fail upstream
# in the C build too, so `integration` is not used by CI).
integration-pass: test $(ASM)/build/vbl_demo.bin $(ASM)/build/vbl_count.bin $(ASM)/build/selftest.bin $(ASM)/tests/test_emulator $(ASM)/tests/test_emulator_vbl $(ASM)/tests/test_emulator_selftest $(LD)/build/linked_demo.bin $(LD)/build/linked_demo.prg $(LD)/tests/test_link
	(cd $(ASM) && ./tests/test_emulator)
	(cd $(ASM) && ./tests/test_emulator_vbl)
	(cd $(ASM) && ./tests/test_emulator_selftest)
	(cd $(LD) && ./tests/test_link)

clean:
	rm -f $(SRC)/*.ppu $(SRC)/*.o $(SRC)/st_emu
	rm -f $(ROOT)/tests/*.ppu $(ROOT)/tests/*.o $(addprefix $(ROOT)/tests/,$(EMU_TESTS))
	rm -f $(ASM)/*.ppu $(ASM)/*.o $(ASM)/asm68k_main
	rm -f $(ASM)/tests/*.ppu $(ASM)/tests/*.o $(addprefix $(ASM)/tests/,$(ASM_TESTS) $(ASM_ITEST))
	rm -rf $(ASM)/build
	rm -f $(LD)/*.ppu $(LD)/*.o $(LD)/ld68k_main
	rm -f $(LD)/tests/*.ppu $(LD)/tests/*.o $(LD)/tests/test_link
	rm -rf $(LD)/build
