; SPDX-License-Identifier: GPL-3.0-or-later
; spr0wr.s - writes lost on sprite 0's first DMA line.
;
; On that line BA falls during PHI2 of cycle 55, not before it. A BA monitor that looks in PHI1 counts the 3 cycles of
; notice from 56, one too many: a write in cycle 58 goes nowhere, the VIC-II has the bus. A 6510 never writes there (it
; takes 4 writes in a row), but a CPU that queues its writes can (turbo), and a 65816's native mode BRK, COP or
; interrupt pushes 4 bytes. (Found with the diagnostic: 148 of 857,025 queued writes, only with sprite 0 on.)
;
; The board, 2026-12-24, before turboWriteSlot() (turbo.h) waited for BA HIGH, cells lost in 3 seconds with sprite 0 (none without it, none with sprite 1): 6510 1MHz 0,
; 20MHz 40, 64MHz 34; 65816 1MHz 0, 20MHz 38-46. BRK: none lost at 1MHz. With the wait: 0 in all five.
;
; Part 1: a changing pattern written to $D800-$D8FF and read back, for 3 seconds each: no sprites, sprite 0, sprite 1.
; Part 2, a 65816 only: BRK in native mode with the stack at $D8FF: the 4 nibbles pushed, read back. 15 seconds
; with sprite 0, 5 without. The display is off (nothing flashes), interrupts too; TOD times it.
;
; Load and RUN (tools/c64term.py load spr0wr.prg --run --exit 60). Result at $D7FF: $00 pass, $FF fail.
;   $C000/1, 2/3, 4/5 cells lost: no sprites, sprite 0, sprite 1; $C008/9.. passes of 256 writes, the same order
;   $C010/1 BRKs with a push lost, sprite 0 on; $C012/3 without; $C018/9, $C01A/B how many BRKs
;   $C014-$C017 pushes lost with sprite 0: P, PCL, PCH, PBR (the 4th to the 1st); $C020 1: a 65816; $C0FF = $A5 done

        .setcpu "65816"
        .a8
        .i8
RES    = $C000
STK    = $D8FF

        .segment "EXEHDR"
        .word basic_end
        .word 10
        .byte $9E, "2061", 0     ; 10 SYS2061
basic_end:
        .word 0

        .segment "CODE"
start:  sei
        tsx
        stx savesp
        lda $01
        sta save01
        lda #$7F
        sta $DC0D
        sta $DD0D
        lda $DC0D
        lda $DD0D
        lda #0
        sta $D01A
        sta $D015
        sta $D017
        sta $D01D
        sta $D010
        sta $D020
        sta $D011                ; no display
        tax
:       sta RES,x
        inx
        bne :-
        ldx #$3F
:       sta $0340,x              ; sprite data: transparent
        dex
        bpl :-
        lda #13
        sta $07F8
        sta $07F9
        lda #100
        sta $D000
        sta $D001
        sta $D002
        sta $D003
        lda #0                   ; TOD: set, so it runs
        sta $DC0F
        sta $DC0B
        sta $DC0A
        sta $DC09
        sta $DC08

        ldy #0                   ; part 1
p1:     sty case
        lda sprites,y
        sta $D015
        lda #30
        jsr timer
pass:   inc pat
        ldx #0
:       txa
        clc
        adc pat
        sta $D800,x
        inx
        bne :-
        nop
:       txa
        clc
        adc pat
        eor $D800,x
        and #$0F
        beq :+
        lda case
        asl
        tay
        jsr count
:       inx
        bne :--
        lda case
        asl
        ora #8
        tay
        jsr count
        jsr expired
        bne pass
        ldy case
        iny
        cpy #3
        bne p1

        lda #0                   ; part 2: INC A is a NOP on a 6510
        .byte $1A
        sta RES+$20
        beq done
        jsr native

done:   lda #0
        sta $D015
        ldx #0
        lda #14
:       sta $D800,x
        inx
        bne :-
        sta $D020
        lda #$1B
        sta $D011
        lda #$81
        sta $DC0D
        lda RES+0
        ldx #5
:       ora RES,x
        dex
        bne :-
        ora RES+$10
        ora RES+$11
        ora RES+$12
        ora RES+$13
        beq :+
        lda #$FF
:       sta $D7FF
        lda #$A5
        sta RES+$FF
        cli
        rts

; RES+Y (16 bits) + 1, held at $FFFF
count:  lda RES,y
        and RES+1,y
        cmp #$FF
        beq :+
        lda RES,y
        clc
        adc #1
        sta RES,y
        lda RES+1,y
        adc #0
        sta RES+1,y
:       rts

; A tenths of a second from now; expired: Z set once they are over
timer:  sta tenths
        lda $DC08
        sta tod
        rts
expired:
        lda $DC08
        cmp tod
        beq :+
        sta tod
        dec tenths
        rts
:       lda #1
        rts

native: lda #$35                 ; the vectors from RAM
        sta $01
        lda #<handler
        sta $FFE6
        lda #>handler
        sta $FFE7
        clc
        xce
        lda #0                   ; what the pushes are: once, no sprites
        sta $D015
        sta mode
        jmp brkgo
got:    ldx #3
:       lda STK-3,x
        and #$0F
        sta want,x
        dex
        bpl :-
        lda #1                   ; with sprite 0
        sta $D015
        sta mode
        lda #150
        jsr timerN
        jmp brkgo
next:   ldx #3                   ; fill the cells with what isn't expected
:       lda want,x
        eor #$0F
        sta STK-3,x
        dex
        bpl :-
        lda RES+$18              ; the BRK's writes around cycle 55 of the sprite's line: a delay that changes
        ldx mode
        cpx #1
        beq :+
        lda RES+$1A
:       and #7
        bne :+
        inc pre                  ; and 9 phases against the wait's 9 cycle loop (a PAL frame is a multiple of 9)
        ldx pre
        cpx #9
        bcc :+
        stz pre
:       ldx pre
:       dex                      ; 5 cycles a turn
        bpl :-
        inc a
        inc a
        tax
:       lda $D012
        cmp #100
        bne :-
:       dex
        bpl :-
brkgo:  rep #$10
        .i16
        ldx #STK
        txs
        sep #$10
        .i8
        lda #1
        clc
        brk
        .byte 0
handler:
        rep #$10
        .i16
        ldx #$01F0               ; a stack of our own
        txs
        sep #$10
        .i8
        lda mode
        beq got
        stz bad
        ldx #3
chk:    lda STK-3,x
        eor want,x
        and #$0F
        beq :+
        inc bad
        lda mode
        cmp #1
        bne :+
        inc RES+$14,x
        bne :+
        dec RES+$14,x
:       dex
        bpl chk
        ldy #$10
        lda mode
        cmp #1
        beq :+
        ldy #$12
:       lda bad
        beq :+
        jsr count
:       tya
        ora #8
        tay
        jsr count
        jsr expired
        beq :+
        jmp next
:       lda mode
        cmp #2
        beq over
        inc mode                 ; without
        stz $D015
        lda #50
        jsr timerN
        jmp next
over:   sec
        xce
        ldx savesp
        dex                      ; (native's return address is still under it)
        dex
        txs
        lda save01
        sta $01
        rts
timerN: jmp timer

sprites: .byte 0, 1, 2
savesp: .byte 0
save01: .byte 0
case:   .byte 0
pat:    .byte 0
tenths: .byte 0
tod:    .byte 0
mode:   .byte 0
bad:    .byte 0
pre:    .byte 0
want:   .byte 0, 0, 0, 0
