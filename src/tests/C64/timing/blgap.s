; SPDX-License-Identifier: GPL-3.0-or-later
; blgap.s - where the CPU stops and restarts around a badline at 1MHz (badline.s: from the second badline of a frame,
; one start alignment in three lost 44 cycles to a badline, not 43, on the board; VICE always 43).
;
; CIA 2 timer A runs free with a period of 63 (latch 62), so a read of $DD04 is the cycle in the line (plus a fixed
; offset). Each run waits for line WLINE then reads $DD04 and stores it, 36 times (LDA abs 4 + STA abs 4 = 8 cycles
; each), across badline WLINE+2. The reads just before and after the gap show where the CPU stopped and restarted.
;
; Load and RUN. $C000 + 64 * run (runs 0-15): the 36 values; $C3FF = $A5 done. No pass/fail: compare with VICE.

.ifndef WLINE
WLINE = $39
.endif
RES  = $C000
RUNS = 16

        .segment "EXEHDR"
        .word basic_end
        .word 10
        .byte $9E, "2061", 0     ; 10 SYS2061
basic_end:
        .word 0

        .segment "CODE"
start:  sei
        lda #$7F
        sta $DC0D
        sta $DD0D
        lda $DC0D
        lda $DD0D
        lda #0
        sta $D01A
        sta $D015
        lda #$1B
        sta $D011
        lda #62
        sta $DD04
        lda #0
        sta $DD05
        lda #$11                 ; timer A continuous, force load, start
        sta $DD0E
        ldx #0
run:    stx $FB
:       lda $D012
        cmp #WLINE
        beq :-
:       lda $D012
        cmp #WLINE
        bne :-
        bit $D011
        bmi :-
body:
        .repeat 36, I
        lda $DD04
        sta buf+I
        .endrepeat
        ldx $FB                  ; copy buf to RES + 64 * run
        txa
        asl
        asl
        asl
        asl
        asl
        asl
        sta $FC
        txa
        lsr
        lsr
        clc
        adc #>RES
        sta $FD
        ldy #35
:       lda buf,y
        sta ($FC),y
        dey
        bpl :-
        ldx $FB
        inx
        cpx #RUNS
        beq done
        jmp run
done:   lda #$A5
        sta RES+$3FF
        lda #0
        sta $D7FF
        lda #$81
        sta $DC0D
        cli
        rts
buf:    .res 36
