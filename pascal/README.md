# Pascal port

This tree is a complete port of the C implementation to Pascal (Free Pascal,
`{$mode objfpc}`), preserving the module structure and behavior:

```
pascal/
  Makefile                 # fpc-based build: make, make test, make integration
  src/
    st_types.pas           # shared records (Machine, M68k, Shifter, MFP, PSG, FDC, IKBD, Blitter)
    st_sys.pas             # bus, I/O page dispatch, scheduler, IPL aggregation
    st_shifter.pas         # Shifter + GLUE video (scalar renderer; the C NEON path is not ported)
    st_mfp.pas             # MFP 68901
    st_psg.pas             # YM2149 PSG
    st_fdc.pas             # WD1772 + DMA + ACSI
    st_ikbd.pas            # 6850 ACIA + IKBD
    st_blitter.pas         # blitter
    st_m68k.pas            # 68000 core + full decoder (m68k_core.c + m68k_ops.c)
    st_machine.pas         # machine lifecycle + run loop
    st_emu.pas             # headless host (program st_emu)
  tests/                   # test_m68k/mfp/video/fdc/integration
  tools/asm68k/            # assembler: o68, asm_types, asm_symtab, asm_image, asm_expr,
                           # asm_encode, asm68k (driver), asm68k_main (program)
  tools/ld68k/             # linker: ld68k_main (program), tests/test_link
```

Build and test:

```sh
make            # builds src/st_emu, tools/asm68k/asm68k_main, tools/ld68k/ld68k_main
make test       # unit tests (emulator + assembler)
make integration # assemble examples with Pascal asm68k, link with Pascal ld68k,
                 # run them on the Pascal emulator
```

The C sources in `../src`, `../tools/asm68k`, `../tools/ld68k` are untouched.
Pascal-produced binaries/objects are byte-identical to the C toolchain's
output for the bundled examples (vbl_demo, vbl_count, selftest, linked_demo).
