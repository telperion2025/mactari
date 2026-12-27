; mod_video.s — linked demo, module 2 of 2 (text only)
;
; Exports fill_screen and set_palette, called from mod_main via jsr.
; Caller passes: a0 = screen base, d1 = loop counter.

        section text
        xdef    fill_screen, set_palette

fill_screen:
        move.l  #$FFFFFFFF,d0   ; fill pattern: all planes -> colour index 15
.loop:  move.l  d0,(a0)+
        dbra    d1,.loop        ; same-section branch: resolved at assembly
        rts

set_palette:
        move.w  #$000F,$FF8240  ; palette 0 (border) = blue
        move.w  #$0F00,$FF825E  ; palette 15 (pixels) = red
        rts
