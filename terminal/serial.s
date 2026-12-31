; SPDX-License-Identifier: GPL-3.0-or-later
; serial.s - the modem: a 6551 at $DE00 or $DF00 (SwiftLink, Turbo232 and the like). irq.s receives.

        .include "chimera-vt.inc"

        .segment "CODE"

; A byte to the modem, if it takes one: a pause's before what is typed
txpump:
txs1:   lda $DE01
        and #$10
        beq txbusy
        lda xchar
        beq @typed
        ldx #0
        stx xchar
        beq txd
@typed: ldx txr
        cpx txw
        beq txbusy
        lda txbuf,x
        inc txr
txd:    sta $DE00
txbusy: rts

; The modem may go on. (NEWPAGE stops it, in the interrupt. A 6551 doesn't send with RTS off, so it is RTS or XON/XOFF.)
release:
        lda rtsoff
        beq :+
        lda #0
        sta rtsoff
        lda #$0B
tkc:    sta $DE02
:       lda xoff
        beq :+
        lda #0
        sta xoff
        lda #XON
        sta xchar
:       rts

; ---- Sending ----

sends:  ldy #0                  ; the string at SP1
:       lda (sp1),y
        beq :+
        jsr send
        iny
        bne :-
:       rts
send:   ldx txw
        sta txbuf,x
        inx
        cpx txr                 ; full: lost
        beq :+
        stx txw
:       rts

        .segment "INIT"
; An ACIA at $DE00 (or $DF00 with no REU). None: a dummy's registers, so nothing else need know
findacia:
        lda #$DE
        jsr @try
        beq @got
        lda hasreu
        ora swapped             ; (the REU that Chimera-VT leaves alone would look like one)
        bne @none
        lda #$DF
        jsr @try
        beq @got
@none:  lda #$10                ; always ready to send
        sta dummy+1
        lda #0
        sta online
        ldx #>dummy
        ldy #<dummy
        jmp @patch
@got:   inc online
        ldy #0
@patch: stx irxs+2              ; X the page, Y the low byte of its registers
        stx irxd+2
        stx irxs2+2
        stx irxd2+2
        stx irxc+2
        stx txs1+2
        stx txd+2
        stx tkc+2
        stx sbm+2
        stx sbk+2
        sty irxd+1
        sty irxd2+1
        sty txd+1
        iny
        sty irxs+1
        sty irxs2+1
        sty txs1+1
        iny
        sty irxc+1
        sty tkc+1
        sty sbm+1
        iny
        sty sbk+1
        rts
@try:   tax                     ; page A: X that, and Z if there is one
        sta @w1+2
        sta @w2+2
        sta @r1+2
        sta @r2+2
        lda #$1E
        jsr @both
        bne @out
        lda #$15
@both:  sta t
@w1:    sta $DE03
        eor #$1F
        and #$0F
        ora #$02                ; no interrupts
        sta t2
@w2:    sta $DE02
@r1:    lda $DE03
        cmp t
        bne @out
@r2:    lda $DE02
        and #$1F
        cmp t2
@out:   rts

        .segment "CODE"
setbaud:
        ldx baud
        lda bauds,x
sbk:    sta $DE03
        lda #$0B                ; DTR, RTS, no interrupts, no parity
sbm:    sta $DE02
        rts

        .segment "RODATA"
bauds:  .byte $16, $18, $1C, $1E        ; (a SwiftLink's crystal doubles the 6551's)
baudl:  .lobytes s_b0, s_b1, s_b2, s_b3
baudh:  .hibytes s_b0, s_b1, s_b2, s_b3
s_b0:   .byte "600", 0
s_b1:   .byte "2400", 0
s_b2:   .byte "9600", 0
s_b3:   .byte "19200", 0
