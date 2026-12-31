; SPDX-License-Identifier: GPL-3.0-or-later
; sidwr.s - every kind of write to the SID, in a known order: the check that the SID Analyser's capture (sidCapture.cpp,
; the console's !sid) misses none, repeats none and keeps the order. tools/sidcap.py runs it on the board and in VICE,
; whose log of SID writes (-sounddev dump) is the reference: the same count and the same hash.
;
; In order: STA abs, the 32 byte mirrors in $D4xx, $D5xx, $D7xx and $D6xx, abs,X
; abs,Y (ind),Y (ind,X) STX STY, the same value again and again, read-modify-writes (two writes each: INC DEC ASL LSR ROL
; ROR), $D419-$D41F (read only: not logged), $D4xx with the I/O banked out (RAM: not logged), $D7FF-$D7E0, then REU
; transfers into the SID (25 registers; 256 bytes into one: a write every cycle), a page-crossing indexed store, and
; 32768 writes as fast as the CPU can (STA abs), far more than the queue holds.
;
; Load and RUN. $D7FF: $00 when done (it has no result of its own).

ptr     = $FB
        .segment "EXEHDR"
        .word basic_end
        .word 10
        .byte $9E, "2061", 0     ; 10 SYS2061
basic_end:
        .word 0

        .segment "CODE"
start:  sei
        ldx #$18                 ; STA abs,X: all of them
        txa
:       sta $D400,x
        eor #$05
        dex
        bpl :-
        lda #$11                 ; STA abs, the mirrors
        sta $D400
        lda #$22
        sta $D421
        lda #$33
        sta $D4E2
        lda #$44
        sta $D503
        lda #$55
        sta $D5E5
        lda #$66
        sta $D706
        lda #$77
        sta $D7E0
        lda #$88
        sta $D607
        sta $D6E8
        ldx #$5A                 ; STX STY
        ldy #$A5
        stx $D40E
        sty $D40F
        ldy #$02                 ; abs,Y, (ind),Y (ind,X)
        lda #$01
        sta $D400,y
        lda #$00
        sta ptr
        lda #$D4
        sta ptr+1
        ldy #$09
        lda #$C3
        sta (ptr),y
        ldx #$00
        lda #$3C
        sta (ptr,x)
        ldy #$05                 ; into the next page: $D4FE+5 = $D503 (the read of $D403 isn't a write)
        lda #$99
        sta $D4FE,y
        lda #$41                 ; the same value again and again
        sta $D404
        sta $D404
        sta $D404
        lda #$40
        sta $D404
        sta $D404
        inc $D405                ; read-modify-writes: two writes each. (They read the last value on the SID's bus,
        dec $D406                ; as a write only register does: the one written just before.)
        asl $D40C
        lsr $D40D
        rol $D413
        ror $D414
        lda #$00
        ldy #$19                 ; the read only registers and the ones that aren't there
:       sta $D400,y
        iny
        cpy #$20
        bne :-
        lda $01                  ; RAM under the I/O
        pha
        and #$F8
        sta $01
        lda #$EE
        sta $D400
        sta $D418
        pla
        sta $01
        ldx #$1F                 ; $D7FF down to $D7E1
:       txa
        cpx #$1F
        beq :+                   ; ($D7FF is the test's result)
        sta $D7E0,x
:       dex
        bne :--

        ldx #$00                 ; the REU: a page out, then 25 bytes into the SID, then 256 into $D412
:       txa
        eor #$6B
        sta $C100,x
        inx
        bne :-
        ldx #$08
:       lda stash,x
        sta $DF02,x
        dex
        bpl :-
        lda #$90                 ; C64 -> REU, now
        sta $DF01
        ldx #$08
:       lda fetch,x
        sta $DF02,x
        dex
        bpl :-
        lda #$91
        sta $DF01
        ldx #$08
:       lda fixed,x
        sta $DF02,x
        dex
        bpl :-
        lda #$91
        sta $DF01

        ldy #$20                 ; 8192 in a row: STA abs
        ldx #$00
:       txa
        sta $D410
        sta $D411
        eor #$FF
        sta $D410
        sta $D411
        inx
        bne :-
        dey
        bne :-
        lda #$00
        ldx #$18
:       sta $D400,x
        dex
        bpl :-
        sta $D7FF
        cli
        rts

; $DF02.. : C64 address, REU address (3), length, interrupt mask, address control
stash:  .word $C100
        .byte 0, 0, 0
        .word 256
        .byte 0, 0
fetch:  .word $D400
        .byte 0, 0, 0
        .word 24                 ; $D400-$D417
        .byte 0, 0
fixed:  .word $D412
        .byte 0, 0, 0
        .word 256
        .byte 0, $80             ; the C64 address fixed
