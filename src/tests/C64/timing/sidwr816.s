; SPDX-License-Identifier: GPL-3.0-or-later
; sidwr816.s - sidwr.s for the 65816's native mode: the writes to the SID its own instructions make, for the SID
; Analyser's capture (sidCapture.cpp). 16 bit stores (low byte first), long and
; indirect addressing, STZ, block moves both ways. (No read-modify-writes: sidwr.s has them.) The reference is VICE's xscpu64:
;   python3 tools/sidcap.py --cfg 65816:1 65816:20 --scpu src/tests/C64/timing/sidwr816.prg
; Load and RUN in 65816 mode only. $D7FF: $00 when done (it has no result of its own).

        .p816
        .segment "EXEHDR"
        .word basic_end
        .word 10
        .byte $9E, "2061", 0     ; 10 SYS2061
basic_end:
        .word 0

        .segment "CODE"
start:  sei
        clc
        xce
        rep #$30
        .a16
        .i16
        lda #$1234
        sta $D400                ; 16 bit STA abs, over the mirrors, into $D418/$D419 (the second not logged)
        sta $D421
        sta $D418
        sta f:$00D502            ; long
        ldx #$0005
        sta $D400,x
        sta f:$00D400,x
        ldy #$5678
        stx $D407
        sty $D40E
        stz $D40A
        lda #$D409               ; (dp),Y and [dp],Y
        sta $FB
        ldy #$0002
        lda #$4321
        sta ($FB),y
        sep #$20
        .a8
        lda #$00
        sta $FD
        lda #$77
        sta [$FB],y
        rep #$20
        .a16

        lda #23                  ; block moves into $D400-$D417, up and down, 40 times
        ldx #40
loop:   phx
        lda #23
        ldx #table
        ldy #$D400
        mvn #$00, #$00
        lda #23
        ldx #table+24
        ldy #$D417
        mvp #$00, #$00
        plx
        dex
        bne loop

        ldx #$0800               ; 16 bit stores one after the other: 8192 writes
:       txa
        sta $D410
        sta $D412
        dex
        bne :-

        ldx #$0016
:       stz $D400,x
        dex
        dex
        bpl :-
        sep #$30
        .a8
        .i8
        stz $D418
        sec
        xce
        lda #$00
        sta $D7FF
        cli
        rts

table:  .repeat 25, I
        .byte $C0 ^ (I * 7)
        .endrepeat
