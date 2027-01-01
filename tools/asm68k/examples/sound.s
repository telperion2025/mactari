; Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE.
; sound.s — YM2149 PSG demo (golden audio-hash test)
;
; Assembles to a flat binary loaded at $0:
;   ../../build/st-emu --bin sound.bin --load 0 --frames 20 --audio out.raw
;
; What it does:
;   - programs PSG channel A: tone period 100, volume 15, tone enabled
;     (mixer $FE: tone A on, noise off)
;   - every VBL the handler sweeps the tone fine-tune register with the
;     frame counter, producing a deterministic rising/falling waveform
;   - main line sleeps in STOP #$2000 between frames
;
; tests/test_compat.c captures the emulated audio stream through the
; audio_samples callback and compares its FNV-1a hash against
; tests/golden/compat.txt.

        org     $0
        dc.l    $8000           ; reset SSP
        dc.l    start           ; reset PC

        org     $70
        dc.l    vbl_handler     ; level-4 autovector (VBL)

        org     $1000
start:
        move.b  #$00,$FF8800    ; select PSG register 0 (tone A fine)
        move.b  #100,$FF8802    ; tone period fine = 100
        move.b  #$01,$FF8800    ; select register 1 (tone A coarse)
        move.b  #$00,$FF8802    ; tone period coarse = 0
        move.b  #$07,$FF8800    ; select register 7 (mixer)
        move.b  #$FE,$FF8802    ; tone A on, noise off, channels B/C off
        move.b  #$08,$FF8800    ; select register 8 (volume A)
        move.b  #$0F,$FF8802    ; volume A = 15

spin:   stop    #$2000          ; sleep until VBL
        bra.s   spin

        org     $2000
vbl_handler:
        move.l  d0,-(sp)
        addq.l  #1,$3000        ; frame counter
        move.b  #$00,$FF8800    ; select PSG register 0
        move.l  $3000,d0
        andi.l  #$FF,d0
        move.b  d0,$FF8802      ; tone fine = frame & $FF (sweep)
        move.l  (sp)+,d0
        rte

        org     $3000
frame_cnt: dc.l  0

        end
