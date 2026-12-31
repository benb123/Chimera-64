; SPDX-License-Identifier: GPL-3.0-or-later
; reu.s - the optional REU: finding it, and DMA that keeps out of the raster interrupt's way.

        .include "chimera-vt.inc"

        .segment "CODE"

; The REU's command X, at most 160 bytes: not while the raster interrupt is due. (It comes on lines with low bits 2;
; 160 cycles and a badline are under 4 lines.)
dma40:  lda $D012               ; at most 40 bytes: later is still in time
        sec
        sbc #3
        and #7
        cmp #6
        bcs dma40
        bcc dgo
dma:    lda how
        bpl :+
        jmp vdma
:       lda $D012
        sec
        sbc #3
        and #7
        cmp #4
        bcs dma
dgo:    stx $DF01
        rts

        .segment "INIT"
; A REU: its banks counted in REUK, HASREU, and how much scrollback fits
noreu:  lda #<96
        sta hmax
        lda #0
        sta hmax+1
        rts
findreu:
        jsr noreu
        ldx #$55                ; do its registers keep what's written?
        stx $DF02
        lda #$AA
        sta $DF03
        cpx $DF02
        bne @no
        cmp $DF03
        bne @no
        ldx #0                  ; every bank's number at its start, from the top: the ones that are there keep theirs
@write: dex
        stx num
        lda #$90
        jsr @one
        cpx #0
        bne @write
@read:  stx num+1               ; then the first that isn't there reads another number
        lda #$91
        jsr @one
        cpx num
        bne @end
        inx
        bne @read
@end:   stx reuk
        cpx #2                  ; (one bank: not one we know)
        bcs :+
        cpx #0
        bne @no
:       lda #1
        sta hasreu
        lda #0                  ; the fill bytes, 0 and $FF
        sta num
        tax
        lda #$90
        jsr @one
        dec num
        lda #1
        sta $DF04
        lda #$90
        jsr @at
        lda reuk                ; 512 records a bank, less the first; at most 32256
        beq @most
        cmp #64
        bcc :+
@most:  lda #64
:       sec
        sbc #1
        asl
        sta hmax+1
        lda #0
        sta hmax
@no:    rts
@one:   ldy #0                  ; NUM, to or from bank X's first byte
        sty $DF04
@at:    ldy #0
        sty $DF05
        stx $DF06
        ldy #<num
        sty $DF02
        ldy #>num
        sty $DF03
        ldy #1
        sty $DF07
        dey
        sty $DF08
        sty $DF09
        sty $DF0A
        sta $DF01
        rts
