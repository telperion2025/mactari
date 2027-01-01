; Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE.
; vbl_demo.s — asm68k demo for the Atari_ST emulator (video output)
;
; Assembles to a flat binary loaded at $0 (reset vectors included):
;   ../../build/st-emu --bin vbl_demo.bin --load 0 --frames 3 --ppm frame.ppm
;
; What it does:
;   - points the shifter at a screen buffer at $10000
;   - fills the first 25 screen rows (1000 long words) with $11111111
;     (every pixel = colour index 1)
;   - sets palette 0 (border / unfilled area) to blue, palette 1 to red
;   - spins forever
;
; Verified pixel-exactly by tests/test_emulator.c (`make integration`).
; For the VBL-interrupt variant see examples/vbl_count.s.

        org     $0
        dc.l    $8000           ; reset SSP
        dc.l    start           ; reset PC

        org     $1000
start:
        move.b  #$01,$FF8201    ; video base high byte -> screen at $10000
        move.b  #$00,$FF8203    ; video base mid
        move.b  #$00,$FF8205    ; video base low

        lea     $10000,a0       ; screen buffer
        move.l  #$11111111,d0   ; fill pattern: every pixel = colour 1
        move.w  #999,d1         ; dbra loops count+1 times -> 1000 longs = 25 rows
fill:
        move.l  d0,(a0)+
        dbra    d1,fill

        move.w  #$000F,$FF8240  ; palette 0 (border/unfilled) = blue
        move.w  #$0F00,$FF8242  ; palette 1 (filled pixels) = red

spin:   bra.s   spin
