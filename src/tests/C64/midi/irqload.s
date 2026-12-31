; SPDX-License-Identifier: GPL-3.0-or-later
; CIA1 timer A interrupts every 317 cycles, no MIDI: as midibg.s's rate. The handler does about the same work.
        .export __LOADADDR__ : absolute = 1
        .segment "LOADADDR"
        .word $9000
        .segment "CODE"
        sei
        lda #0
        sta $37
        sta $33
        lda #$90
        sta $38
        sta $34
        lda #<irq
        sta $0314
        lda #>irq
        sta $0315
        lda #<316
        sta $DC04
        lda #>316
        sta $DC05
        lda #$11
        sta $DC0E
        cli
        rts
irq:    lda $DC0D
        ldx #10
:       dex
        bne :-
        jmp $EA81
