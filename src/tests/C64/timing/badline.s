; SPDX-License-Identifier: GPL-3.0-or-later
; badline.s - cycles a badline takes from the CPU at 1MHz, measured with CIA 2 timer B (VICE irqdma tests 1-7 read
; timer B one cycle low with sprites off: the CPU lost one cycle too many somewhere in its window).
;
; A window of 110 NOPs (220 cycles, every cycle a read) started in line $31 always covers all of badline $33 (YSCROLL
; 3) and no other. Run with the screen off and on: on a real C64 the badline takes exactly 43 cycles (12-54) from a
; NOP stream. With SPR (sprite 0 at Y $31, lines $32 on) the screen-off and screen-on windows have the same sprite
; fetches, so the difference is still the badline's alone: 43 + the 3 BA notice cycles of sprite 0 it now overlaps
; (cycles 55-57: BA stays low from the badline straight into sprite 0's notice) = 40 + ... measured, see $C0F0.
;
; Load and RUN (tools/c64term.py load badline.prg --run --exit 10). Result at $D7FF: $00 pass, $FF fail.
;   $C000+n screen off, run n; $C040+n screen on, run n (timer B lo); $C0F0 off-on of run 0; $C0FF = $A5 done

RES  = $C000
.ifndef WLINE
WLINE = $31
.endif
RUNS = 32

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
.ifdef SPR
        lda #$31
        sta $D001
        lda #$80
        sta $D000
        lda #1
.else
        lda #0
.endif
        sta $D015
        lda #$FF
        sta $DD06
        sta $DD07

        lda #$0B                 ; screen off
        sta $D011
        ldx #0
off:    jsr measure
        sta RES,x
        inx
        cpx #RUNS
        bne off
        lda #$1B                 ; screen on, YSCROLL 3
        sta $D011
        ldx #0
on:     jsr measure
        sta RES+$40,x
        inx
        cpx #RUNS
        bne on

.ifdef FOREVER
        jmp start                ; (for probing the board while it runs: never ends)
.endif
        sec
        lda RES
        sbc RES+$40
        sta RES+$F0
        ldx #0                   ; pass if every run agrees and the badline took 43
chk:    lda RES,x
        cmp RES
        bne bad
        lda RES+$40,x
        cmp RES+$40
        bne bad
        inx
        cpx #RUNS
        bne chk
        lda RES+$F0
        cmp #43
        bne bad
        lda #0
        beq fin
bad:    lda #$FF
fin:    sta $D7FF
        lda #$A5
        sta RES+$FF
        lda #0
        sta $D015
        lda #$1B
        sta $D011
        lda #$81
        sta $DC0D
        cli
        rts

measure:
:       lda $D012                ; wait for line $31 (of the next frame; not $131)
        cmp #WLINE
        beq :-
:       lda $D012
        cmp #WLINE
        bne :-
        bit $D011
        bmi :-
        lda #$19                 ; force load timer B ($FFFF) and start it
        sta $DD0F
        .repeat 110
        nop
        .endrepeat
        lda $DD06
        rts
