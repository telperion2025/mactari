; Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE.
; bounce.s — VBL-synced bouncing ball demo (golden frame-hash test)
;
; Assembles to a flat binary loaded at $0:
;   ../../build/st-emu --bin bounce.bin --load 0 --frames 10 --ppm f.ppm
;
; What it does:
;   - points the shifter at a screen buffer at $10000 (low res)
;   - clears the screen, sets palette 0 = white, palette 1 = red ramp
;   - installs a VBL handler that erases a 16x16 ball (plane 0 words),
;     moves it by (vel_x, vel_y), bounces off the screen edges, redraws
;     it, and cycles the palette-1 red channel with the frame counter
;   - main line sleeps in STOP #$2000 between frames
;
; Every frame produces a different, fully deterministic image —
; tests/test_compat.c compares per-frame framebuffer hashes against
; tests/golden/compat.txt.  Also exercises MOVEM with predec/postinc
; register lists (mask reversal) inside a real interrupt handler.

        org     $0
        dc.l    $8000           ; reset SSP
        dc.l    start           ; reset PC

        org     $70
        dc.l    vbl_handler     ; level-4 autovector (VBL)

        org     $1000
start:
        move.b  #$01,$FF8201    ; video base high -> screen at $10000
        move.b  #$00,$FF8203    ; video base mid
        move.b  #$00,$FF8205    ; video base low

        lea     $10000,a0       ; clear screen: 200 rows * 160 bytes
        move.w  #7999,d1        ; 8000 long words
        moveq   #0,d0
cls:    move.l  d0,(a0)+
        dbra    d1,cls

        move.w  #$0777,$FF8240  ; palette 0 = white
        move.w  #$0700,$FF8242  ; palette 1 = red (cycled by handler)

        bsr     draw_ball       ; initial ball image

spin:   stop    #$2000          ; sleep until VBL (IPL 0, supervisor)
        bra.s   spin

; ---- ball drawing -------------------------------------------------------
; draw_ball / erase_ball share the row loop; d6 = word value to write.
; Ball is 16x16 pixels, x always a multiple of 16 (one word per row,
; plane 0 only -> colour index 1).

draw_ball:
        move.w  #$FFFF,d6
        bra.s   ball_rows
erase_ball:
        moveq   #0,d6
ball_rows:
        movem.l d0-d5/a0,-(sp)
        move.l  ball_y,d0
        move.w  #160,d1
        mulu    d1,d0           ; d0 = y * 160 (y <= 184, fits in a word)
        move.l  ball_x,d1
        lsr.l   #4,d1           ; word column = x / 16
        lsl.l   #3,d1           ; * 8 bytes per word-column
        add.l   d1,d0
        move.l  #$10000,d2
        add.l   d2,d0           ; d0 = $10000 + y*160 + (x/16)*8
        move.l  d0,a0
        move.w  #15,d5          ; 16 rows
rowloop:
        move.w  d6,(a0)         ; plane-0 word of this row
        lea     160(a0),a0      ; next row
        dbra    d5,rowloop
        movem.l (sp)+,d0-d5/a0
        rts

; ---- VBL handler ---------------------------------------------------------
vbl_handler:
        movem.l d0-d7/a0-a6,-(sp)
        bsr.w   erase_ball

        ; --- update X (bounds 0..304, step +/-16) ---
        move.l  ball_x,d0
        add.l   vel_x,d0
        moveq   #0,d2
        cmp.l   d2,d0
        ble.s   bx_bounce       ; x <= 0
        move.l  #304,d2
        cmp.l   d2,d0
        bge.s   bx_bounce       ; x >= 304
        bra.s   bx_store
bx_bounce:
        move.l  vel_x,d2
        moveq   #0,d3
        sub.l   d2,d3           ; d3 = -vel_x
        move.l  d3,vel_x
        moveq   #0,d2
        cmp.l   d2,d0
        bge.s   bx_clamp_hi
        moveq   #0,d0           ; clamp low
bx_clamp_hi:
        move.l  #304,d2
        cmp.l   d2,d0
        ble.s   bx_store
        move.l  #304,d0         ; clamp high
bx_store:
        move.l  d0,ball_x

        ; --- update Y (bounds 0..184, step +/-2) ---
        move.l  ball_y,d0
        add.l   vel_y,d0
        moveq   #0,d2
        cmp.l   d2,d0
        ble.s   by_bounce
        move.l  #184,d2
        cmp.l   d2,d0
        bge.s   by_bounce
        bra.s   by_store
by_bounce:
        move.l  vel_y,d2
        moveq   #0,d3
        sub.l   d2,d3
        move.l  d3,vel_y
        moveq   #0,d2
        cmp.l   d2,d0
        bge.s   by_clamp_hi
        moveq   #0,d0
by_clamp_hi:
        move.l  #184,d2
        cmp.l   d2,d0
        ble.s   by_store
        move.l  #184,d0
by_store:
        move.l  d0,ball_y

        bsr.w   draw_ball

        ; --- palette 1 red ramp: (frame & 7) << 8 ---
        addq.l  #1,frame_cnt
        move.l  frame_cnt,d0
        andi.l  #$7,d0
        lsl.l   #8,d0
        move.w  d0,$FF8242

        movem.l (sp)+,d0-d7/a0-a6
        rte

        org     $3000
ball_x:  dc.l    32
ball_y:  dc.l    40
vel_x:   dc.l    16
vel_y:   dc.l    2
frame_cnt: dc.l  0

        end
