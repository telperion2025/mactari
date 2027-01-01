; Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE.
; mod_video.s — linked demo, module 2 of 2 (text only)
;
; Exports fill_screen and set_palette, called from mod_main via jsr.
; Caller passes: a0 = screen base, d1 = loop counter.

        section text
        xdef    fill_screen, set_palette

fill_screen:
        move.l  #$11111111,d0   ; fill pattern: colour index 1 everywhere
.loop:  move.l  d0,(a0)+
        dbra    d1,.loop        ; same-section branch: resolved at assembly
        rts

set_palette:
        move.w  #$000F,$FF8240  ; palette 0 (border) = blue
        move.w  #$0F00,$FF8242  ; palette 1 (pixels) = red
        rts
