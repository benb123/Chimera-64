; SPDX-License-Identifier: GPL-3.0-or-later
; vdc.s - the screen driver for the Chimera-64's own 80 columns (a C128's VDC at $D600), in place of screen.s's drawing.
;
; The records, slots, scrollback and menu are screen.s's; what it would draw as pixels goes to the VDC as characters and
; attributes, and it scrolls by itself. HOW is $80 while it shows. 40 columns are the C64's screen on the board too.
; Which one shows is the board's KERNAL hook's: ESC X, printed (main.s switched the KERNAL off, but its hook is a read).
;
; In this mode the raster interrupt, $D011, $D018 and the sprites are the board's: a CIA timer empties the ACIA.

        .include "chimera-vt.inc"

junk    = conved+128            ; the colour RAM is the board's as well: what screen.s would store there

.macro  ready                   ; (at once on the board; a real VDC takes its time)
        bit $D600
        bpl *-3
.endmacro

        .segment "BOARD"

; The VDC's RAM from A (high), Y (low) on, for $D601
setaddr:
        ldx #18
        stx $D600
        ready
        sta $D601
        inx
        stx $D600
        ready
        sty $D601
        ldx #31
        stx $D600
        rts

; The attribute to write with: colour, underlined $20, reversed $40
curatt: lda currev
        and #$40
        sta t
        lda curul
        and #$20
        ora t
        ora curcol
        sta t
        rts

; The cursor's place, for characters; then the same for attributes
here:   lda cx
        clc
        adc gb
        tay
        sty save
        lda gb+1
        adc #0
        sta t2
        jmp setaddr
hereatt:
        jsr curatt
        ldy save
        lda t2
        ora #8
        jmp setaddr

; scr_put's: the character CH
vput:   ldy cx
        lda ch
        sta (tp),y
        jsr here
        ldx ch
        lda vcode,x
        ready
        sta $D601
        jsr hereatt
        ldx ch
        lda vattr,x
        eor t
        ready
        sta $D601
        lda cx
        lsr
        bcs :+
        adc #CELLS
        sta save
        jmp putattl
:       adc #CELLS-1
        sta save
        jmp putattr

; scr_put2's: CH and CH2
vput2:  ldy cx
        lda ch
        sta (tp),y
        iny
        lda ch2
        sta (tp),y
        jsr here
        ldx ch
        lda vcode,x
        ready
        sta $D601
        ldx ch2
        lda vcode,x
        ready
        sta $D601
        jsr hereatt
        ldx ch
        lda vattr,x
        eor t
        ready
        sta $D601
        ldx ch2
        lda vattr,x
        eor t
        ready
        sta $D601
        jmp put2att

; rowptr's: GB is where row X starts in the VDC's RAM. Keeps X and Y
vrowptr:
        lda #<junk
        sta cp
        lda #>junk
        sta cp+1
        lda rowl,x
        sta gb
        lda rowh,x
        sta gb+1
        rts

; render's: cells RC to RC1 of the row at GB, from the record at RP
vrender:
        lda rc
        asl
        pha
        adc gb
        tay
        sty save
        lda gb+1
        adc #0
        sta vhi
        jsr setaddr
        lda rc1
        sec
        rol                     ; the last character
        sta vend
        pla
        tay
@char:  lda (rp),y
        tax
        lda vcode,x
        ready
        sta $D601
        cpy vend
        iny
        bcc @char
        ldy save
        lda vhi
        ora #8
        jsr setaddr
@cell:  lda rc
        clc
        adc #CELLS
        tay
        lda (rp),y
        sta vhi
        and #$0F
        sta t
        lda vhi                  ; left: reversed bit 4, underlined 6
        and #$10
        asl
        asl
        ora t
        sta t2
        lda vhi
        and #$40
        lsr
        ora t2
        sta t2
        lda rc
        asl
        tay
        lda (rp),y
        tax
        lda vattr,x
        eor t2
        ready
        sta $D601
        lda vhi                  ; right: 5 and 7
        and #$20
        asl
        ora t
        sta t2
        lda vhi
        and #$80
        lsr
        lsr
        ora t2
        sta t2
        iny
        lda (rp),y
        tax
        lda vattr,x
        eor t2
        ready
        sta $D601
        ldx rc
        inc rc
        cpx rc1
        bcc @cell
        rts

; refresh's: rows ROWT to ROWB have changed: VOP how
vrefresh:
        ldx vop
        lda #0
        sta vop
        dex
        beq @up
        dex
        beq @down
        dex
        beq @blank
        ldx rowt                ; any way: drawn again
:       jsr rowrec
        jsr rendrow
        cpx rowb
        inx
        bcc :-
        rts
@blank: ldx rowt
        jmp vblank
@up:    ldx rowt                ; the rows below, up: as one block (the addresses move on)
        cpx rowb
        beq @blank
        lda #0
        jsr @plane
        lda #8
        jsr @plane
        ldx rowb
        jmp vblank
@plane: sta t2
        ldx rowt
        inx
        jsr from
        dex
        jsr to
        ldy #30
        sty $D600
:       ready
        lda #80
        sta $D601
        inx
        cpx rowb
        bcc :-
        rts
@down:  ldx rowb                ; from the bottom
        cpx rowt
        beq vblank
:       lda #0
        jsr @one
        lda #8
        jsr @one
        dex
        cpx rowt
        bne :-
        jmp vblank
@one:   sta t2                  ; row X-1 to X
        dex
        jsr from
        inx
        jsr to
        ldy #30
        sty $D600
        ready
        lda #80
        sta $D601
        rts

; A copy's source or destination: row X, T2 0 for characters or 8 for attributes. Keep X
from:   ldy #24                 ; R24 bit 7: copy
        sty $D600
        ready
        lda #$A0
        sta $D601
        ldy #32
        .byte $2C
to:     ldy #18
        sty $D600
        ready
        lda rowh,x
        ora t2
        sta $D601
        iny
        sty $D600
        ready
        lda rowl,x
        sta $D601
        rts

; Row X blank, in ECELL's colour
vblank: ldy #24
        sty $D600
        ready
        lda #$20
        sta $D601
        lda #0
        sta t2
        lda #' '
        jsr @fill
        lda #8
        sta t2
        lda ecell
        and #$30                ; reversed
        beq :+
        lda #$40
:       sta t
        lda ecell
        and #$0F
        ora t
@fill:  pha
        jsr to
        ldy #31
        sty $D600
        ready
        pla
        sta $D601
        ldy #30
        sty $D600
        ready
        lda #79
        sta $D601
        rts

; scr_cursor's: the board draws the KERNAL's cursor, from its zero page
vcursor:
        lda cx
        sta $D3
        lda cy
        sta $D6
        lda curvis
        eor #1
        ora hview
        ora hview+1
        ora menuon
        sta $CC
        rts

; To the board's 80 columns. venter: from the C64's screen; vstart: they show already
venter: lda #0
        sta $D015
        jsr vicoff
        jsr escx
        jmp vready
vstart: jsr vicoff
vready: ldx #39
        stx $D600
        ready
        lda #$0E                ; lower and upper case (the board's screen editor)
        sta $D6F9
        ldx #39                 ; and ASCII's { | } ~ \ ^ _, the text's own colours, colour cells
        stx $D600
        ready
        lda $D601
        ldy hasr39
        bne :+
        sta r39                 ; (the user's: vquit)
        inc hasr39
:       ora #1+4+8
        sta $D601
        lda #$80
        sta how
        rts

; The raster interrupt off, the CIA's on, and the VIC as the KERNAL has it
vicoff: sei
        lda #0
        sta $D01A
        lda #1
        sta $D019
        ldp $FFFE, irqv
        lda #<399               ; (a byte at 19200 every 513 cycles, and badlines or the board hold an interrupt up)
        sta $DC04
        lda #>399
        sta $DC05
        lda #$81
        sta $DC0D
        lda #$11
        sta $DC0E
        cli
        bit board               ; (showing already: hands off)
        bmi @done
        lda $DD00
        ora #3
        sta $DD00
        lda #$17
        sta $D018
        lda #$C8
        sta $D016
        lda #$1B
        sta $D011
@done:  lda #1
        sta board
        rts

; Back to the C64's: vicon (main.s) does the rest
vleave: jsr escx
        lda #0
        sta how
        jmp vicon

; CTRL + <- then T: the board swaps the program that waits back in; Chimera-VT as it is waits in its place, or ends (A 1).
; The code that does it (src/vicFeed.cpp SWAP_CODE) is in the KERNAL by then. Back here at VRESUME, with this stack
; pointer. Not started by the board: nothing happens
SWAP_AT = $E4B7
vaway:  lda #0
vswap:  ldx swapped
        beq @no
        pha
        cmp #1
        beq @screen
        lda #0
        sta curkey
        lda flow                ; the modem waits
        beq @rts
        lda #XOFF
        sta xoff
        sta xchar
        lda frame
        clc
        adc #10
        sta t
@wait:  jsr txpump
        lda xchar
        beq @screen
        lda frame
        cmp t
        bne @wait
        beq @screen
@rts:   jsr rtspause
@screen:
        jsr other
        beq :+
        jsr vicoff              ; (its timer: ESCX waits)
        jsr escx
:       sei
        lda #$7F
        sta $DC0D
        lda $DC0D
        lda #0
        sta $D01A
        lda #$37
        sta $01
        pla
        sta $D6F7
        jmp SWAP_AT
@no:    rts
vresume:
        sei
        cld
        lda #$35
        sta $01
        jsr vicoff
        jsr other
        beq :+
        jsr escx
:       lda how
        bmi :+
        jsr vicon
        jmp @go
:       jsr vready
@go:    lda #15                 ; the bell
        sta $D418
        lda #$40
        sta $D401
        lda #$09
        sta $D405
        jmp release

; NZ: the program's screen isn't the one Chimera-VT is on (the board's 80 columns or the C64's screen)
other:  lda $D6F5
        and #2
        beq :+
        lda #$80
:       eor how
        and #$80
        rts

; The end: back to the program ESC T left; else R39 as it was
vquit:  lda #1
        jsr vswap
        lda hasr39
        beq :+
        ldx #39
        stx $D600
        ready
        lda r39
        sta $D601
:       rts

; The REU's command X, at most 160 bytes: with time for it before the timer's next interrupt
vdma:   lda $DC05
        beq vdma                ; (256 cycles or more to go)
        stx $DF01
        rts

; ESC X, and time for the board to change over
escx:   lda #$1B
        sta $D7
        lda $D6FD
        lda #'X'
        sta $D7
        lda $D6FD
        lda frame
        clc
        adc #10
:       cmp frame
        bne :-
        rts

irqv:   sta ia
        stx ix
        lda $DC0D
        dec tickc
        bne :+
        lda #42                 ; FRAME about 60 times a second
        sta tickc
        inc frame
:       jmp irxs2

rowl:   .repeat 25, R
        .byte <(R * 80)
        .endrepeat
rowh:   .repeat 25, R
        .byte >(R * 80)
        .endrepeat
        .include "vdc.inc"
