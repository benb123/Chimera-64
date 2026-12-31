; SPDX-License-Identifier: GPL-3.0-or-later
; cycles.s - instruction cycle counts at 1MHz, measured with CIA 2 timer B (VICE irqdma tests 1-7 read timer B one
; cycle low after an IRQ handler's STA $DD0F + RTI, even with no sprites).
;
; Each variant: force load timer B ($DD0F = $19), a body of exactly 12 cycles, LDA $DD06. All variants must read the
; same value as variant 0 (12 cycles of NOP). Screen blanked (no badlines), sprites off, interrupts off.
;
; Load and RUN (tools/c64term.py load cycles.prg --run --exit 10). Result at $D7FF: $00 pass, $FF fail.
;   $C000+n variant n's timer B value (3 runs each must agree: $C020+n, $C040+n), $C0FF = $A5 done

RES = $C000
NV  = 13

        .segment "EXEHDR"
        .word basic_end
        .word 10
        .byte $9E, "2061", 0     ; 10 SYS2061
basic_end:
        .word 0

        .macro tstart
        lda #$19
        sta $DD0F
        .endmacro
        .macro tend n
        lda $DD06
        sta RES+n,x
        .endmacro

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
        lda #$0B                 ; screen off: no badlines
        sta $D011
:       lda $D012                ; from the next frame on (DEN only counts at line $30)
        cmp #$F8
        bne :-
        lda #$FF
        sta $DD06
        lda #0
        sta $DD07
        ldx #0
run:
        ; 0: NOP x6
        tstart
        nop
        nop
        nop
        nop
        nop
        nop
        tend 0
        ; 1: RTI (6) + NOP x3
        lda #>r1
        pha
        lda #<r1
        pha
        php
        tstart
        rti
r1:     nop
        nop
        nop
        tend 1
        ; 2: JSR (6) + RTS (6)
        tstart
        jsr sub
        tend 2
        ; 3: LDA $DD04 (4) + NOP x4  (CIA 2 read)
        tstart
        lda $DD04
        nop
        nop
        nop
        nop
        tend 3
        ; 4: LDA $DC04 (4) + NOP x4  (CIA 1 read)
        tstart
        lda $DC04
        nop
        nop
        nop
        nop
        tend 4
        ; 5: STA $DC07 (4) + NOP x4  (CIA 1 write)
        tstart
        sta $DC07
        nop
        nop
        nop
        nop
        tend 5
        ; 6: PHP (3) PLP (4) BIT $02 (3) NOP
        tstart
        php
        plp
        bit $02
        nop
        tend 6
        ; 7: CLI SEI CLI SEI CLI SEI (nothing pending)
        tstart
        cli
        sei
        cli
        sei
        cli
        sei
        tend 7
        ; 8: INC $C800 (6) + NOP x3
        tstart
        inc $C800
        nop
        nop
        nop
        tend 8
        ; 9: STA $DD0F again (restarts B: 8 cycles to the read, so 4 more than variant 0) + NOP x4
        tstart
        lda #$19
        sta $DD0F
        nop
        nop
        nop
        nop
        tend 9
        ; 10: PHA (3) PLA (4) BIT $02 (3) NOP
        tstart
        pha
        pla
        bit $02
        nop
        tend 10

        ; 11: RTI restoring I = 0 (nothing pending) + NOP x3
        lda #>r11
        pha
        lda #<r11
        pha
        lda #0
        pha                      ; P with I = 0
        tstart
        rti
r11:    nop
        nop
        nop
        sei
        lda $DD06                ; (the SEI after: 2 cycles more than variant 1)
        sta RES+11,x
        ; 12: a real CIA 1 IRQ; its handler returns (I = 0) to a fixed NOP x3, as variant 1 (VICE irqdma's timer B)
        stx $FB
        lda #$35                 ; KERNAL out: the IRQ vector at $FFFE in RAM
        sta $01
        lda #<irqh
        sta $FFFE
        lda #>irqh
        sta $FFFF
        lda #$20
        sta $DC04
        lda #0
        sta $DC05
        lda #$81
        sta $DC0D
        lda #$19                 ; timer A one shot, force load, start
        sta $DC0E
        cli
:       jmp :-
irqh:   bit $DC0D
        tsx
        lda #<r12
        sta $0102,x
        lda #>r12
        sta $0103,x
        tstart
        rti
r12:    nop
        nop
        nop
        lda $DD06
        sei
        ldx $FB
        sta RES+12,x
        lda #$7F
        sta $DC0D
        lda $DC0D
        lda #$37
        sta $01

        txa
        clc
        adc #$20
        tax
        cpx #$60
        beq done
        jmp run

done:   ldx #0                   ; pass if every variant of every run reads as variant 0 of run 0 (but 9: +4)
        ldy #0
chk:    lda RES,x
        cmp RES+$20,x
        bne bad
        cmp RES+$40,x
        bne bad
        inx
        cpx #NV
        bne chk
        ldx #1
chk2:   lda RES,x
        cpx #9
        bne :+
        sec
        sbc #4                   ; variant 9: 8 cycles from its second STA to the read, not 12
:       cpx #11
        bne :+
        clc
        adc #2                   ; variant 11: the SEI before the read
:       cmp RES
        bne bad
        inx
        cpx #NV
        bne chk2
        lda #0
        beq fin
bad:    lda #$FF
fin:    sta $D7FF
        lda #$A5
        sta RES+$FF
        lda #$1B
        sta $D011
        lda #$25                 ; the KERNAL's CIA 1 timer IRQ back (PAL)
        sta $DC04
        lda #$40
        sta $DC05
        lda #$11
        sta $DC0E
        lda #$81
        sta $DC0D
        cli
        rts

sub:    rts
