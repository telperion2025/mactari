; Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE.
; selftest.s — asm68k milestone-2 self-test, run on the Atari_ST emulator
;
; Exercises the newly added instructions: shifts/rotates (register and
; memory), movem (both directions, predecrement), bit ops (static and
; dynamic), addx/subx, abcd/sbcd, mulu/divu, chk, cmpm, exg, link/unlk,
; move usp, pea, tas, ori/andi/eori to ccr, plus the dcb/align directives.
;
; Protocol: each test leaves result in d0, expected value in d1, then
; `jsr check`.  check increments the counter at $3000 and, on mismatch,
; the error counter at $3004.  tests/test_emulator_selftest.c verifies
; $3000 == 37 and $3004 == 0.

        org     $0
        dc.l    $8000           ; reset SSP
        dc.l    start           ; reset PC

        org     $1000
start:
        ; --- shifts/rotates, register form ---
        move.l  #$80000000,d0
        lsr.l   #4,d0
        move.l  #$08000000,d1
        jsr     check           ; 1

        moveq   #1,d0
        asl.w   #3,d0
        moveq   #8,d1
        jsr     check           ; 2

        move.w  #$8001,d0
        ror.w   #1,d0           ; -> $C000
        move.w  #$C000,d1
        jsr     check           ; 3
        rol.w   #1,d0           ; -> $8001
        move.w  #$8001,d1
        jsr     check           ; 4

        move.l  #$12345678,d0
        swap    d0
        move.l  #$56781234,d1
        jsr     check           ; 5

        ; --- memory shift ---
        lea     buf,a0
        move.w  #1,(a0)
        asl     (a0)
        clr.l   d0
        move.w  (a0),d0
        moveq   #2,d1
        jsr     check           ; 6

        ; --- movem both directions (predecrement reversal) ---
        move.l  #$11111111,d0
        move.l  #$22222222,d1
        move.l  #$33333333,d2
        move.l  #$1000,a0
        movem.l d0-d2/a0,-(sp)
        moveq   #0,d0
        moveq   #0,d1
        moveq   #0,d2
        move.l  #0,a0
        movem.l (sp)+,d0-d2/a0
        move.l  d1,d4
        move.l  #$11111111,d1
        jsr     check           ; 7  d0
        move.l  d4,d0
        move.l  #$22222222,d1
        jsr     check           ; 8  d1
        move.l  d2,d0
        move.l  #$33333333,d1
        jsr     check           ; 9  d2
        move.l  a0,d0
        move.l  #$1000,d1
        jsr     check           ; 10 a0
        move.l  sp,d0
        move.l  #$8000,d1
        jsr     check           ; 11 sp balanced

        ; --- bit ops ---
        moveq   #0,d0
        bset    #3,d0
        moveq   #8,d1
        jsr     check           ; 12
        bclr    #3,d0
        moveq   #0,d1
        jsr     check           ; 13
        bchg    #0,d0
        moveq   #1,d1
        jsr     check           ; 14
        btst    #0,d0           ; bit set -> Z=0
        sne     d0
        move.l  #$FF,d1
        jsr     check           ; 15
        moveq   #0,d0
        btst    #5,d0           ; bit clear -> Z=1
        seq     d0
        move.l  #$FF,d1
        jsr     check           ; 16
        move.w  #$A5,buf
        bset    #9,buf          ; static form, memory: word bit 9 = high byte bit 1
        clr.l   d0
        move.b  buf,d0
        moveq   #2,d1
        jsr     check           ; 17

        ; --- addx/subx with X ---
        andi    #$EF,ccr        ; clear X
        moveq   #-1,d0
        moveq   #-1,d1
        addx.w  d0,d1           ; low word: $FFFF+$FFFF+0 = $FFFE w/ carry, X=1
        move.l  d1,d0
        move.l  #$FFFFFFFE,d1
        jsr     check           ; 18
        clr.l   d0
        move.l  #$0000FFFE,d1
        subx.w  d1,d0           ; check's addq cleared X: 0 - $FFFE - 0 -> $0002
        move.l  d0,d0
        move.l  #$00000002,d1
        jsr     check           ; 19

        ; --- mulu / divu ---
        move.w  #$0100,d0
        move.w  #$0100,d1
        mulu    d1,d0           ; $00010000
        move.l  #$00010000,d1
        jsr     check           ; 20
        move.l  #$00010000,d0
        move.w  #$0100,d1
        divu    d1,d0           ; quotient $100, remainder 0
        move.l  #$00000100,d1
        jsr     check           ; 21

        ; --- chk (in range: no exception, d1 unchanged; regression: CHK.W
        ;     used to be decoded as NEGX.L, which would corrupt d1) ---
        moveq   #5,d0
        moveq   #10,d1
        chk     d1,d0
        move.l  d1,d0
        moveq   #10,d1
        jsr     check           ; 22

        ; --- cmpm ---
        lea     buf,a0
        lea     buf+4,a1
        move.b  #1,(a0)
        move.b  #1,(a1)
        cmpm.b  (a0)+,(a1)+     ; equal -> Z=1
        seq     d0
        move.l  #$FF,d1
        jsr     check           ; 23
        move.l  a0,d0           ; a0 (not a7) advances by 1 for .b
        lea     buf+1,a1
        move.l  a1,d1
        jsr     check           ; 24

        ; --- abcd / sbcd ---
        clr.l   d0
        clr.l   d1
        move.b  #$09,d0
        move.b  #$01,d1
        abcd    d0,d1           ; $09+$01 = $10
        move.l  d1,d0
        move.b  #$10,d1
        jsr     check           ; 25
        clr.l   d0
        move.b  #$01,d0
        sbcd    d0,d1           ; $10-$01 = $0F
        move.l  d1,d0
        move.b  #$0F,d1
        jsr     check           ; 26

        ; --- exg ---
        moveq   #1,d0
        moveq   #2,d1
        exg     d0,d1
        moveq   #2,d1
        jsr     check           ; 27 d0==2
        moveq   #1,d1           ; restore d1 before second exg
        exg     d0,d1
        moveq   #1,d1
        jsr     check           ; 28 d0==1

        ; --- link / unlk / move usp ---
        move.l  sp,a5
        link    a6,#-16         ; push a6, a6=sp, sp=a6-16
        move.l  a6,d0
        move.l  a5,d1
        sub.l   #4,d1
        jsr     check           ; 29 a6 == old_sp-4
        unlk    a6
        move.l  sp,d0
        move.l  a5,d1
        jsr     check           ; 30 sp restored
        move.l  a7,usp
        move.l  usp,a1
        move.l  a7,d0
        move.l  a1,d1
        jsr     check           ; 31

        ; --- pea / tas ---
        lea     buf,a0
        pea     (a0)
        move.l  (sp),d0
        move.l  a0,d1
        jsr     check           ; 32
        addq.l  #4,sp
        clr.l   d0
        move.b  #$80,d0
        tas     d0              ; bit7 already set -> $80, N set
        clr.l   d1
        move.b  #$80,d1
        jsr     check           ; 33

        ; --- ori/eori to ccr ---
        andi    #$E0,ccr
        ori     #5,ccr
        move.w  sr,d0
        and.w   #$1F,d0
        moveq   #5,d1
        jsr     check           ; 34
        andi    #$E0,ccr        ; check's cmp.l set Z; reset ccr first
        ori     #5,ccr
        eori    #1,ccr
        move.w  sr,d0
        and.w   #$1F,d0
        moveq   #4,d1
        jsr     check           ; 35

        ; --- dcb/align data area ---
        lea     buf,a0
        clr.l   d0
        move.b  6(a0),d0        ; align padding byte -> 0
        moveq   #0,d1
        jsr     check           ; 36
        clr.l   d0
        move.b  8(a0),d0        ; dcb.b 8,$AA region
        move.l  #$AA,d1
        jsr     check           ; 37

done:
        bra.s   done

        ; check: d0 = result, d1 = expected
check:
        addq.l  #1,$3000
        cmp.l   d0,d1
        beq.s   .ok
        addq.l  #1,$3004
.ok:
        rts

        org     $2000
buf:    dcb.b   6,0             ; dcb directive
        align   4               ; 2 padding bytes (buf+6, buf+7)
        dcb.b   8,$AA

        end
