; SPDX-License-Identifier: GPL-3.0-or-later
; sidmute.s - writes to the SID's envelopes and control registers take their cycles, whatever the board does with them.
;
; The SID drums' mute (midi/midi.cpp, hotSidMute()) decides what the SID gets before each $D4xx write is put on the bus:
; if that took too long the write, and the program after it, would be a cycle late.
;
; Screen off. CIA 1's timer A counts, 8 times each: (1) 200 notes on three voices, one after the other write (envelope
; first, then the gate, as the players do), (2) the REU writing 256 bytes to $D412, a control register, one a cycle.
; Then the chip itself, read back from voice 3 ($D41C, its envelope): the most in ~70ms of a note $81 with AD/SR
; $0A00 (in the list: 0 if muted) and with $0B00 (not in it: it must sound).
;
; Load and RUN (tools/c64term.py load sidmute.prg --run --exit 30). Needs a REU. $D7FF: $00 the times are right, $FF not.
;   With !midi drums both: $00. With midi: $FF now and then, one cycle at most (the REU's on either CPU, a note's on the
;   65816 at 1MHz). It leaves CIA 1's timer changed: reset before the next test.
;   $C000/1 time 1, $C002/3 time 2 (the last wrong one, or the right ones), $C004 envelope of $0A00, $C005 of $0B00

RES   = $C000
.ifndef T1
T1    = $D823                   ; 200 * 51 cycles, and 4
T2    = $FEF8                   ; 256, and 7
.endif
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
        lda $DC0D
        lda #0
        sta bad
        sta $D015
        lda #$0B                 ; screen off, from the next frame
        sta $D011
        ldx #3
:       bit $D011
        bpl :-
:       bit $D011
        bmi :-
        dex
        bne :--
        ldx #0
:       txa                      ; the REU's bytes: gates on and off, waveforms
        sta $C100,x
        inx
        bne :-
        ldx #8
:       lda stash,x
        sta $DF02,x
        dex
        bpl :-
        lda #$90
        sta $DF01

        lda #8
        sta rounds
round:  jsr arm
        ldx #200
        lda #$11
        sta $DC0E                ; start, loading $FFFF
note:   lda #$0A
        sta $D405
        lda #$00
        sta $D406
        lda #$81
        sta $D404
        sta $D40B
        sta $D412
        lda #$80
        sta $D404
        sta $D40B
        sta $D412
        inc $D404
        dex
        bne note
        lda #$00
        sta $DC0E
        ldx #<T1
        ldy #>T1
        jsr check
        ldy #0
        jsr keep

        jsr arm
        ldx #8
:       lda fixed,x
        sta $DF02,x
        dex
        bpl :-
        ldx #$91
        lda #$11
        ldy #$00
        sta $DC0E
        stx $DF01
        sty $DC0E
        ldx #<T2
        ldy #>T2
        jsr check
        ldy #2
        jsr keep
        dec rounds
        bne round

        lda #$0A
        jsr sound
        sta RES+4
        lda #$0B
        jsr sound
        sta RES+5

        lda #$1B
        sta $D011
        lda #$81
        sta $DC0D
.ifdef OUT                       ; (to find the times: VICE's exit code)
        lda RES+OUT
.else
        lda bad
.endif
        cli
        sta $D7FF
        rts

arm:    lda #$FF
        sta $DC04
        sta $DC05
        rts
check:  lda $DC04
        sta got
        lda $DC05
        sta got+1
        cpx got
        bne :+
        cpy got+1
        beq :++
:       lda #$FF
        sta bad
        sec
        rts
:       clc
        rts
keep:   bcs :+                   ; the last wrong time, or the first round's
        lda rounds
        cmp #8
        bne :++
:       lda got
        sta RES,y
        lda got+1
        sta RES+1,y
:       rts

sound:  pha                      ; voice 3's note with AD = A, SR = 0: the most its envelope reads
        lda #$00
        sta $D412
        sta $D413
        sta $D414
        ldx #40                  ; ~50ms: the last note is gone
        ldy #0
:       dey
        bne :-
        dex
        bne :-
        pla
        sta $D413
        lda #$81
        sta $D412
        lda #0
        sta most
        ldx #14                  ; (~70ms: the SID's envelope can start 33ms late, its ADSR bug)
:       lda $D41C
        cmp most
        bcc :+
        sta most
:       dey
        bne :--
        dex
        bne :--
        lda #$00
        sta $D412
        lda most
        rts

stash:  .word $C100
        .byte 0, 0, 0
        .word 256
        .byte 0, 0
fixed:  .word $D412
        .byte 0, 0, 0
        .word 256
        .byte 0, $80             ; the C64 address fixed
bad:    .byte 0
got:    .word 0
most:   .byte 0
rounds: .byte 0
