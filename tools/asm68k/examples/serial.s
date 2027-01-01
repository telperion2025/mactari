; Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE.
; serial.s — RS-232 USART host-bridge demo (full-duplex integration test)
;
; Assembles to a flat binary loaded at $0.
;
; What it does:
;   - programs the baud generator (timer D, delay mode, prescale /4,
;     data 4 -> 153.6 kHz) and the MFP 68901 USART for 9600 8N1
;     (UCR $88: clock /16, 8 data bits, 1 stop bit, no parity), then
;     enables the transmitter (TSR bit 0) and receiver (RSR bit 0)
;   - transmits the greeting "ST>" (polling TSR bit 7 = buffer empty;
;     each char takes 10 bit times = ~1.04 ms at 9600 baud)
;   - then polls RSR bit 7 = receive buffer full; each received byte is
;     stored into a 16-byte buffer at $4000 and echoed back out of the
;     transmitter
;   - after 16 bytes it spins forever at `done`
;
; tests/test_serial.c runs this binary with a host capture callback on
; m->serial_tx and injects bytes with serial_rx_push(), verifying both
; directions of the virtualized RS-232 link at the programmed baud rate.

        org     $0
        dc.l    $8000           ; reset SSP
        dc.l    start           ; reset PC

        org     $1000
start:
        move.b  #$01,$FFFA1D    ; TCDCR: timer D prescale /4 (low nibble)
        move.b  #$04,$FFFA25    ; TDDR: 4 -> 2.4576 MHz / 4 / 4 = 153.6 kHz
        move.b  #$88,$FFFA29    ; UCR: /16 -> 9600 baud, 8N1
        move.b  #$01,$FFFA2D    ; TSR bit0: transmitter enable
        move.b  #$01,$FFFA2B    ; RSR bit0: receiver enable
        lea     msg,a0          ; greeting "ST>"
send:   move.b  (a0)+,d0
        beq.s   recv            ; NUL terminator -> start receiving
        move.b  d0,$FFFA2F      ; UDR: queue byte (TSR bit7 clears)
twait:  move.b  $FFFA2D,d0      ; TSR
        btst    #7,d0           ; buffer empty?
        beq.s   twait
        bra.s   send
recv:   lea     $4000,a0        ; receive buffer
        lea     $4010,a1        ; buffer end (16 bytes)
rloop:  move.b  $FFFA2B,d0      ; RSR
        btst    #7,d0           ; buffer full?
        beq.s   rloop
        move.b  $FFFA2F,d0      ; UDR: read byte (clears buffer full)
        move.b  d0,(a0)+        ; store into buffer
        move.b  d0,$FFFA2F      ; echo back to the host
ewait:  move.b  $FFFA2D,d0      ; wait for the echo to finish
        btst    #7,d0
        beq.s   ewait
        cmpa.l  a1,a0           ; buffer full?
        bne.s   rloop
done:   bra.s   done

msg:    dc.b    "ST>",0

        end
