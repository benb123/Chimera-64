; SPDX-License-Identifier: GPL-3.0-or-later
; w80chars.s - programs' own characters on the 80 columns, defined as on a C128: VDC RAM $2000 + code * 16 + line (upper case
; set) and $3000 (lower), R18/R19 the address, R31 the data, R30 blocks. src/w80font.h.
;
; LOAD and RUN with the 80 columns showing. Also right on a C128's VDC (x128 -80col -go64): R22 says how wide the
; characters are ($45: 5 pixels, the board's; $78: 8), and what only the board does isn't checked there.
; Prints OK, or the check, what it wanted and what it got. $02A7: 0 running, 1 OK, else $80 + the check; $02A8 want, $02A9 got.
; All the characters are put back at the end.
;
; Build: cl65 -t c64 -C ../c64-asm.cfg w80chars.s -o w80chars.prg

result  = $02A7
want    = $02A8
got     = $02A9
sum     = $FB                    ; and $FC
sum1    = $FD
                                 ; (sum1: 2 bytes)
chrout  = $FFD2
CH      = 112                    ; a corner: the same in both lower case sets
A1      = $3000 + CH * 16

        .segment "EXEHDR"
        .word basic_end
        .word 10
        .byte $9E, "2061", 0     ; 10 SYS2061
basic_end:
        .word 0

        .segment "CODE"
start:  lda #0
        sta result
        ldx #22                  ; 1: R22, the width
        jsr rreg
        and #$0F
        sta wide
        cmp #8
        beq is8
        lda #$45
        sta want
        ldx #22
        jsr rreg
        ldy #1
        jsr check
        ldx #22                  ; 2: and it can't be changed
        lda #$78
        jsr wreg
        ldx #22
        jsr rreg
        ldy #2
        jsr check
is8:
        jsr sumchars             ; 3, 4: all of $2000-$3FFF read and written back: the same after it, and the screen too
        lda sum
        sta sum1
        lda sum+1
        sta sum1+1
        jsr sumscreen
        lda sum
        sta scr1
        lda sum+1
        sta scr1+1
        jsr copyall
        jsr sumchars
        lda sum1
        sta want
        lda sum
        ldy #3
        jsr check
        lda sum1+1
        sta want
        lda sum+1
        ldy #3
        jsr check
        jsr sumscreen
        lda scr1
        sta want
        lda sum
        ldy #4
        jsr check
        lda scr1+1
        sta want
        lda sum+1
        ldy #4
        jsr check

        ldx #15                  ; the character as it was
:       txa
        pha
        jsr line
        jsr rdata
        sta was
        pla
        tax
        lda was
        sta old,x
        dex
        bpl :-

        ldx #0                   ; 5: a new one, read back: the leftmost pixels
:       txa
        pha
        jsr line
        pla
        tax
        pha
        lda new,x
        jsr wdata
        pla
        tax
        inx
        cpx #8
        bne :-
        jsr same                 ; (Y: the check)
        .byte 5

        ldx #39                  ; 6: the colour cells changed over and back: the picture is worked out again, the character stays
        jsr rreg
        sta r39
        eor #$0C
        ldx #39
        jsr wreg
        jsr wait
        lda r39
        ldx #39
        jsr wreg
        jsr wait
        jsr same
        .byte 6

        lda wide                 ; 7: the ASCII option (the board's): the same character
        cmp #8
        beq c128
        lda r39
        eor #$01
        ldx #39
        jsr wreg
        jsr same
        .byte 7
        lda r39
        ldx #39
        jsr wreg
        lda #<(A1 + $800)        ; 8: code + 128: always the reverse
        ldy #>(A1 + $800)
        jsr addr
        lda new
        and #$F8
        eor #$FF
        sta want
        jsr rdata
        ldy #8
        jsr check
        lda #8                   ; 9: lines 8-15 aren't there
        jsr line
        lda #$FF
        jsr wdata
        lda #8
        jsr line
        lda #0
        sta want
        jsr rdata
        ldy #9
        jsr check
c128:
        lda #0                   ; 10: a block filled (R30)
        jsr line
        ldx #24
        jsr rreg
        sta r24
        and #$7F
        ldx #24
        jsr wreg
        lda #$A8
        jsr wdata                ; (this one is a write too: 7 more)
        ldx #30
        lda #7
        jsr wreg
        ldx #7
:       txa
        pha
        jsr line
        lda #$A8
        sta want
        jsr rdata
        ldy #10
        jsr check
        pla
        tax
        dex
        bpl :-
        lda #<($3000 + 1 * 16)
        ldy #>($3000 + 1 * 16)
        jsr addr
        ldx #0
:       jsr rdata
        sta buf,x
        inx
        cpx #8
        bne :-
        lda #0                   ; 11: a block copied: A's (code 1), lines 0-7
        jsr line
        lda r24
        ora #$80
        ldx #24
        jsr wreg
        lda #>($3000 + 1 * 16)
        ldx #32
        jsr wreg
        lda #<($3000 + 1 * 16)
        ldx #33
        jsr wreg
        ldx #30
        lda #8
        jsr wreg
        lda r24
        ldx #24
        jsr wreg
        ldx #7
:       txa
        pha
        jsr line
        pla
        tax
        pha
        lda buf,x
        sta want
        jsr rdata
        ldy #11
        jsr check
        pla
        tax
        dex
        bpl :-

        ldx #15                  ; 12: put back, everything is as at the start
:       txa
        pha
        jsr line
        pla
        tax
        pha
        lda old,x
        jsr wdata
        pla
        tax
        dex
        bpl :-
        jsr sumchars
        lda sum1
        sta want
        lda sum
        ldy #12
        jsr check
        jsr sumscreen
        lda scr1
        sta want
        lda sum
        ldy #13
        jsr check

        lda #1
        sta result
        ldx #0
:       lda ok,x
        beq :+
        jsr chrout
        inx
        bne :-
:       lda #0
        sta $D7FF
        rts

; the 8 lines of CH against new. The byte after the JSR: the check
same:   pla
        sta ret
        pla
        sta ret+1
        inc ret
        bne :+
        inc ret+1
:       lda ret
        sta rd+1
        lda ret+1
        sta rd+2
rd:     lda $FFFF
        sta num
        ldx #7
:       txa
        pha
        jsr line
        pla
        tax
        pha
        lda new,x
        ldy wide
        cpy #8
        beq :+
        and #$F8
:       sta want
        jsr rdata
        ldy num
        jsr check
        pla
        tax
        dex
        bpl :--
        lda ret+1
        pha
        lda ret
        pha
        rts

check:  sta got                  ; A against want; Y: the check's number. Doesn't return if it's wrong
        cmp want
        beq :+
        tya
        ora #$80
        sta result
        ldx #0
@1:     lda fail,x
        beq @2
        jsr chrout
        inx
        bne @1
@2:     lda result
        and #$7F
        jsr hex
        lda want
        jsr hex
        lda got
        jsr hex
        lda #$FF
        sta $D7FF
        ldx #$F6
        txs
        jmp ($A002)
:       rts
hex:    pha
        lda #' '
        jsr chrout
        pla
        pha
        lsr
        lsr
        lsr
        lsr
        jsr nib
        pla
        and #15
nib:    cmp #10
        bcc :+
        adc #6                   ; (and the carry)
:       adc #'0'
        jmp chrout

wait:   lda #20                  ; 20 jiffies: the board looks at R39 every 60ms at most
        clc
        adc $A2
:       cmp $A2
        bne :-
        rts

sumchars:                        ; $2000-$3FFF, 16 bits
        lda #<$2000
        ldy #>$2000
        ldx #$20
        bne sumit
sumscreen:                       ; $0000-$0FFF: the screen and the attributes
        lda #0
        tay
        ldx #$10
sumit:  stx pages
        jsr addr
        lda #0
        sta sum
        sta sum+1
        tax
:       jsr rdata
        clc
        adc sum
        sta sum
        bcc :+
        inc sum+1
:       asl sum                  ; (rotated: the order counts)
        rol sum+1
        bcc :+
        inc sum
:       inx
        bne :---
        dec pages
        bne :---
        rts

copyall:                         ; each page of $2000-$3FFF read, then written
        lda #$20
        sta page
@1:     lda #0
        ldy page
        jsr addr
        ldx #0
:       jsr rdata
        sta buf,x
        inx
        bne :-
        lda #0
        ldy page
        jsr addr
        ldx #0
:       lda buf,x
        jsr wdata
        inx
        bne :-
        inc page
        lda page
        cmp #$40
        bne @1
        rts

line:   clc                      ; CH's line A
        adc #<A1
        ldy #>A1
addr:   pha                      ; the update address: A low, Y high
        tya
        stx savex
        ldx #18
        jsr wreg
        inx
        pla
        jsr wreg
        ldx savex
        rts
rdata:  stx savex2
        ldx #31
        jsr rreg
        ldx savex2
        rts
wdata:  stx savex2
        ldx #31
        jsr wreg
        ldx savex2
        rts
wreg:   stx $D600
:       bit $D600
        bpl :-
        sta $D601
        rts
rreg:   stx $D600
:       bit $D600
        bpl :-
        lda $D601
        rts

new:    .byte $FF, $80, $88, $97, $A5, $5A, $13, $E8
ok:     .byte "w80chars ok", 13, 0
fail:   .byte "w80chars failed: check, want, got", 0

        .segment "BSS"
wide:   .res 1
scr1:   .res 2
r39:    .res 1
r24:    .res 1
was:    .res 1
num:    .res 1
ret:    .res 2
page:   .res 1
pages:  .res 1
savex:  .res 1
savex2: .res 1
old:    .res 16
buf:    .res 256
