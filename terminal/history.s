; SPDX-License-Identifier: GPL-3.0-or-later
; history.s - the scrollback: 128 lines in RAM, or 512 for each 64KB of a REU after the first.

        .include "chimera-vt.inc"

        .segment "CODE"

; RP or the REU's registers for scrollback record NUM. X: bank, for the REU
histadr:
        lda num+1
        lsr
        sta t
        lda num
        ror
        tax                     ; NUM / 2 (low), its bit 0 in the carry
        lda #0
        ror
        sta $DF04
        stx $DF05
        inc t
        lda t
        sta $DF06
        lda #RECWIDE+1
        sta $DF07
        lda #0
        sta $DF08
        rts

histram:
        lda num
        lsr
        tax
        lda #0
        ror
        sta wp
        txa
        clc
histhi: adc #>HISTRAM
        sta wp+1
        rts

; Slot Y's record added
histadd:
        lda hhead
        sta num
        lda hhead+1
        sta num+1
        lda hasreu
        beq @cpu
        jsr histadr
        lda recl,y
        sta $DF02
        lda rech,y
        sta $DF03
        ldx #$90
        jsr dma
        jmp @count
@cpu:   jsr histram
        lda recl,y
        sta @f0+1
        clc
        adc #40
        sta @f1+1
        adc #40
        sta @f2+1
        lda rech,y
        sta @f0+2
        sta @f1+2
        sta @f2+2
        lda wp
        sta @t0+1
        adc #40
        sta @t1+1
        adc #40
        sta @t2+1
        lda wp+1
        sta @t0+2
        sta @t1+2
        sta @t2+2
        ldx #39
@f0:    lda $FFFF,x
@t0:    sta $FFFF,x
@f1:    lda $FFFF,x
@t1:    sta $FFFF,x
@f2:    lda $FFFF,x
@t2:    sta $FFFF,x
        dex
        bpl @f0
        lda wide
        ldy #RECWIDE
        sta (wp),y
@count: inc hhead
        bne :+
        inc hhead+1
:       lda hhead
        cmp hmax
        lda hhead+1
        sbc hmax+1
        bcc :+
        lda #0
        sta hhead
        sta hhead+1
:       lda hcount
        cmp hmax
        lda hcount+1
        sbc hmax+1
        bcs :+
        inc hcount
        bne :+
        inc hcount+1
:       rts

; Half a screen back, or on
histup: lda hview
        clc
        adc #ROWS/2
        sta hview
        bcc :+
        inc hview+1
:       lda hcount
        cmp hview
        lda hcount+1
        sbc hview+1
        bcs histshow
        lda hcount
        sta hview
        lda hcount+1
        sta hview+1
        jmp histshow
histdn: lda hview
        sec
        sbc #ROWS/2
        sta hview
        lda hview+1
        sbc #0
        sta hview+1
        bcs histshow
histend:
        lda #0
        sta hview
        sta hview+1
histshow:
        lda hview
        ora hview+1
        bne :+
        jsr scr_redraw
        jmp status
:       jsr scr_cursor
        jsr status
        lda hhead               ; NUM: the top row's record, HHEAD - HVIEW
        sec
        sbc hview
        sta num
        lda hhead+1
        sbc hview+1
        sta num+1
        bcs :+
        lda num
        adc hmax
        sta num
        lda num+1
        adc hmax+1
        sta num+1
:       ldx #0
@row:   txa                     ; X lines of HVIEW from there, then the screen
        cmp hview
        lda #0
        sbc hview+1
        bcc @hist
        txa
        sec
        sbc hview
        tay
        lda slotmap,y
        tay
        lda recl,y
        sta rp
        lda rech,y
        sta rp+1
        jmp @draw
@hist:  stx cnt
        lda hasreu
        beq @ram
        jsr histadr
        lda #<txtmp
        sta $DF02
        sta rp
        lda #>txtmp
        sta $DF03
        sta rp+1
        ldx #$91
        jsr dma
        jmp @next
@ram:   jsr histram
        lda wp
        sta rp
        lda wp+1
        sta rp+1
@next:  ldy #RECWIDE            ; from the other width?
        lda (rp),y
        cmp wide
        beq :+
        jsr conv
        ldp rp, conved
:       inc num
        bne :+
        inc num+1
:       lda num
        cmp hmax
        lda num+1
        sbc hmax+1
        bcc :+
        lda #0
        sta num
        sta num+1
:       ldx cnt
@draw:  jsr rendrow
        inx
        cpx #ROWS
        beq :+
        jmp @row
:       rts
