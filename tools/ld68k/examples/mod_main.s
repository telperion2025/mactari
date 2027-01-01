; Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE.
; mod_main.s — linked demo, module 1 of 2 (text + data)
;
; Assemble with:  asm68k -c -o mod_main.o68 mod_main.s
; Link with:      ld68k -o linked_demo.bin mod_main.o68 mod_video.o68
;
; The text section starts at $0 when linked, so the reset vectors at the
; top of this file land at absolute $0/$4.  fill_screen/set_palette live
; in the other module (resolved by the linker); msg lives in data.

        section text
        dc.l    $8000           ; offset $0: reset SSP
        dc.l    _start          ; offset $4: reset PC (reloc)
        org     $70
        dc.l    0               ; VBL vector unused (IPL stays 7)
        org     $100
_start:
        xdef    _start
        xref    fill_screen, set_palette

        move.b  #$01,$FF8201    ; video base high byte -> screen at $10000
        move.b  #$00,$FF8203    ; video base mid
        move.b  #$00,$FF8205    ; video base low
        lea     $10000,a0       ; screen buffer
        move.w  #999,d1         ; 1000 longs = 25 rows (dbra runs count+1)
        jsr     fill_screen     ; external call -> ABS32 relocation
        jsr     set_palette     ; external call -> ABS32 relocation
        move.l  #msg,$4000      ; data symbol   -> ABS32 relocation
spin:   bra.s   spin

        section data
msg:    dc.b    "OK",0
