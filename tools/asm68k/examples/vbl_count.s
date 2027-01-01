; Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE.
; vbl_count.s — asm68k demo for the Atari_ST emulator (VBL interrupts)
;
; Assembles to a flat binary loaded at $0:
;   ../../build/st-emu --bin vbl_count.bin --load 0 --frames 3
;
; What it does:
;   - installs a VBL handler via the level-4 autovector at $70
;   - STOP #$2000 puts the CPU to sleep with IPL 0 (supervisor)
;   - every VBL wakes it, runs the handler (counter++ at $3000), RTEs
;     back to just after the STOP, and the bra.s loops back into STOP
;
; After 3 frames the counter at $3000 must be 3 and the stack balanced
; (SSP back at $8000) — checked by tests/test_emulator_vbl.c.
;
; This exercises: org/dc.l vectors, the standard MOVE-free STOP path,
; interrupt entry exiting STOP, 32-bit PC exception frames vs RTE,
; addq to absolute, and dbra-free looping.

        org     $0
        dc.l    $8000           ; reset SSP
        dc.l    start           ; reset PC

        org     $70
        dc.l    vbl_handler     ; level-4 autovector (VBL)

        org     $1000
start:
spin:
        stop    #$2000          ; SR = supervisor, IPL 0; sleep until VBL
        bra.s   spin

        org     $2000
vbl_handler:
        addq.l  #1,$3000        ; VBL counter
        rte
