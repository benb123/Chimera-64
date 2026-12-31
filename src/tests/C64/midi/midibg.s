; SPDX-License-Identifier: GPL-3.0-or-later
; midibg.s - MIDI under a BASIC program: notes ($90 and two bytes that count) sent and received without end, both by interrupt, checked in order.
; Sequential or Namesoft registers. The UART's loopback, TX and RX joined, or tools/usbmidi.py echo. Load, then SYS 36864: BASIC's memory ends below it.
;   $9FF0-2 received, $9FF3/4 not the byte expected (low first)
CTRL = $DE00
TX   = $DE01
STAT = $DE02
RX   = $DE03
RES  = $9FF0
        .export __LOADADDR__ : absolute = 1
        .segment "LOADADDR"
        .word $9000
        .segment "CODE"
        sei
        lda #0
        ldx #7
:       sta RES,x
        dex
        bpl :-
        sta phase
        sta phase+1
        sta value
        sta value+1
        sta $37                  ; BASIC's top: $9000
        sta $33
        lda #$90
        sta $38
        sta $34
        lda #3
        sta CTRL
        lda $0314
        sta old
        lda $0315
        sta old+1
        lda #<irq
        sta $0314
        lda #>irq
        sta $0315
        lda #<nmi
        sta $0318
        lda #>nmi
        sta $0319
        lda #$B5                 ; / 16, 8N1, both interrupts
        sta CTRL
        cli
        rts
irq:    lda STAT
        bmi :+
        jmp (old)
:       jsr serve
        jmp $EA81
nmi:    pha
        txa
        pha
        tya
        pha
        jsr serve
        jmp $EA81
serve:  lda STAT
        lsr
        bcc :+
        lda RX
        sta got
        ldx #0
        jsr next
        cmp got
        beq ok
        inc RES+3
        bne ok
        inc RES+4
ok:     inc RES
        bne :+
        inc RES+1
        bne :+
        inc RES+2
:       lda STAT
        and #2
        beq :+
        ldx #1
        jsr next
        sta TX
:       rts
; The next byte of the stream X (0 in, 1 out): $90 and two data bytes that count, over and over
next:   dec phase,x
        bpl :+
        lda #2
        sta phase,x
        lda #$90
        rts
:       inc value,x
        lda value,x
        and #$7F
        rts
phase:  .byte 0, 0
value:  .byte 0, 0
got:    .byte 0
old:    .word 0
