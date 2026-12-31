; SPDX-License-Identifier: GPL-3.0-or-later
; irq.s - the raster interrupt: the rows' $D018, and the ACIA's bytes into the receive buffer.

        .include "chimera-vt.inc"

        .segment "CODE"

; Every 8 lines all the way round the frame, on the last line of each text row. It writes the next row's $D018 between
; that line's last character fetch (cycle 54) and the next line's first matrix fetch (cycle 15). It also empties the
; ACIA, whose bytes at 19200 come every 513 cycles; this runs every 504. So: no SEI, and no DMA over its time (dma). And
; the ACIA first: after $D018 a badline would hold up some of the reads by 43 cycles.

irq:    sta ia
        stx ix
        ldx #0
irxs:   lda $DE01
        and #$08
        beq irnone
irxd:   lda $DE00
irxw:   sta RXBUF
        inc irxw+1
        bne irset
        inx                     ; a new page: below, there's no time here
irset:  nop
        nop
        nop
irqd:   lda d018t               ; (the operand: this row's)
        sta $D018

        cpx #0
        beq irnext
        jsr newpage

irnext: ldx ri                  ; the next one
        lda rnextl,x
        sta $D012
        lda rnexth,x
        sta $D011
        lda #1
        sta $D019
        inx
        cpx nirq
        bcc :+
        ldx #0
:       stx ri
        txa
        clc
        adc #<d018t
        sta irqd+1
        cpx #25
        bne :+
        inc frame
:
irxs2:  lda $DE01               ; and the ACIA again: the longest time between two looks is then ~440 cycles
        and #$08
        beq irdone
        lda irxw+1
        sta irxw2+1
        lda irxw+2
        sta irxw2+2
irxd2:  lda $DE00
irxw2:  sta $FFFF
        inc irxw+1
        bne irdone
        jsr newpage
irdone: ldx ix
        lda ia
        rti

irnone: nop                     ; as long as with a byte: 17 cycles more
        nop
        nop
        nop
        nop
        nop
        nop
        jmp irset
nmi:    rti

newpage:
        ldx irxw+2
        inx
        cpx #>(RXBUF+$1000)
        bcc :+
        ldx #>RXBUF
:       stx irxw+2
        txa                     ; 3KB waiting: ask for a pause
        sec
        sbc rxr+1
        and #$0F
        cmp #$0C
        bcc :+
        lda flow
        beq rtspause
        sta xoff                ; (again with every page: a lost one doesn't matter)
        lda #XOFF
        sta xchar
:       rts
rtspause:
        lda #$03
        sta rtsoff
irxc:   sta $DE02
        rts

        .segment "INIT"
; The frame's interrupt lines: 50 (the line above row 0) and every 8 on, the last step what's left of the frame
rasters:
        lda #0
        sta num
        sta num+1
:       bit $D011               ; how many lines: the highest number seen
        bpl :-
@max:   lda $D012
        cmp num
        bcc :+
        sta num
:       bit $D011
        bmi @max
        inc num                 ; lines - 256: 56, 7 or 6
        lda #50
        sta t                   ; the line, low
        lda #0
        sta t2                  ; and high
        ldx #0
@next:  lda t
        clc
        adc #8
        sta t
        bcc :+
        inc t2
:       lda t2
        beq @store
        lda t
        cmp num
        bcc @store
        sbc num                 ; round to the next frame
        sta t
        dec t2
        inc num+1
@store: lda num+1
        beq @put
        lda t
        cmp #50
        bcs @last
@put:   lda t
        sta rnextl,x
        lda #$1B
        ldy t2
        beq :+
        ora #$80
:       sta rnexth,x
        inx
        bne @next
@last:  lda #50
        sta rnextl,x
        lda #$1B
        sta rnexth,x
        inx
        stx nirq
        rts

        .assert >d018t = >(d018t+39), lderror, "d018t crosses a page (irqd)"
