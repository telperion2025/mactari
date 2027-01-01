; Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE.
; keys.s — IKBD keyboard echo demo (scripted-input integration test)
;
; Assembles to a flat binary loaded at $0.
;
; What it does:
;   - polls the IKBD ACIA status register ($FFFC00, RDRF = bit 0)
;   - each received byte is read from $FFFC02 and stored into a 16-byte
;     buffer at $4000
;   - when the buffer is full it spins forever at `done`
;
; tests/test_compat.c injects scancodes with ikbd_key() and verifies the
; buffer contents at $4000 — exercising the ACIA status/data read path
; (status reads return the 6850 STATUS register, not the control register).

        org     $0
        dc.l    $8000           ; reset SSP
        dc.l    start           ; reset PC

        org     $1000
start:
        lea     $4000,a0        ; receive buffer
        lea     $4010,a1        ; buffer end (16 bytes)
loop:
        move.b  $FFFC00,d0      ; ACIA status
        btst    #0,d0           ; RDRF?
        beq.s   loop
        move.b  $FFFC02,d0      ; read data (clears RDRF)
        move.b  d0,(a0)+
        cmpa.l  a1,a0           ; buffer full?
        bne.s   loop
done:   bra.s   done

        end
