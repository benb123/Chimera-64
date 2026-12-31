; SPDX-License-Identifier: GPL-3.0-or-later


; 6502 Assembler program indicate badlines. For comparison with a real 64.

    SEI         ; Disable interrupts

waitBadline:
    lda $d012	    ; current raster line
    sbc $d011	    ; substract fine scroll register
    and #$07	    ; mask upper bits
    cmp #$00
    bne waitBadline	; wait a little longer

    ; Some colour changes enough to move to the next badline.
;    ldy #10
;loopSome:    
    inc 53280
    inc 53281
    dec 53280
    dec 53281
;    dey 
;    bne loopSome

    jmp waitBadline

