; SPDX-License-Identifier: GPL-3.0-or-later
; w80frame.s - a window with its own frame characters on the 80 columns: how a program does it on both a C128's VDC and the
; Chimera-64's own 80 columns. LOAD and RUN with the 80 columns showing (or x128 -80col -go64); a key ends it, with the
; characters put back.
;
; The same VDC addresses and registers on both. Only the patterns differ: R22's low 4 bits are the width a character
; shows, 5 or 8 pixels, from a byte's left. Horizontal lines are $FF either way.
; It takes screen codes 112-119 of the lower case set ($3000), shown with attribute bit 7.
;
; Build: cl65 -t c64 -C ../c64-asm.cfg w80frame.s -o w80frame.prg

        .segment "EXEHDR"
        .word basic_end
        .word 10
        .byte $9E, "2061", 0     ; 10 SYS2061
basic_end:
        .word 0

N       = 8                      ; characters
CODE1   = 112                    ; the first
TL      = CODE1 + 0
TR      = CODE1 + 1
BL      = CODE1 + 2
BR      = CODE1 + 3
HZ      = CODE1 + 4
VT      = CODE1 + 5
VR      = CODE1 + 6
CLOSE   = CODE1 + 7
WX      = 20                     ; the window
WY      = 6
WW      = 40
WH      = 11
ptr     = $FB
dst     = $FD
ATTR    = $8E                    ; bit 7: the lower case set; colour 14

        .segment "CODE"
start:  lda #0                   ; the characters as they are: to put back
        sta n
@1:     jsr setchar
        ldy #0
:       jsr rdata
        ldx n
        jsr oldp
        sta (ptr),y
        iny
        cpy #8
        bne :-
        inc n
        lda n
        cmp #N
        bne @1
        ldx #22                  ; how wide?
        jsr rreg
        and #15
        cmp #8
        lda #<five
        ldy #>five
        bcc :+
        lda #<eight
        ldy #>eight
:       jsr define

        lda #0                   ; the window, row by row
        sta row
@2:     lda row
        clc
        adc #WY
        tax                      ; the row's address: 80 * it + WX
        lda #WX
        sta dst
        lda #0
        sta dst+1
:       lda dst
        clc
        adc #80
        sta dst
        bcc :+
        inc dst+1
:       dex
        bne :--
        lda dst
        ldy dst+1
        jsr addr
        ldx #0                   ; which characters
        lda row
        beq @3
        ldx #3
        cmp #WH - 1
        bne @3
        ldx #6
@3:     lda parts,x
        jsr wdata
        ldy #WW - 2
        lda parts+1,x
:       jsr wdata
        dey
        bne :-
        lda parts+2,x
        jsr wdata
        lda dst                  ; the attributes, $0800 on
        pha
        lda dst+1
        clc
        adc #8
        tay
        pla
        jsr addr
        ldy #WW
        lda #ATTR
:       jsr wdata
        dey
        bne :-
        inc row
        lda row
        cmp #WH
        bne @2

        lda #<(WY * 80 + WX + 2) ; the close button and the title
        ldy #>(WY * 80 + WX + 2)
        jsr addr
        ldx #0
:       lda title,x
        beq :+
        jsr wdata
        inx
        bne :-
:       jsr $FFE4                ; a key
        beq :-
        lda #<old
        ldy #>old
        jsr define
        lda #147
        jmp $FFD2

parts:  .byte TL, HZ, TR, VT, 32, VR, BL, HZ, BR
title:  .byte CLOSE, 32, 79, 14, 5, 32, 16, 18, 15, 7, 18, 1, 13, 44, 32, 2, 15, 20, 8, 32, 13, 1, 3, 8, 9, 14, 5, 19, 32, 0   ; One program, both machines

define: sta src                  ; N characters of 8 bytes at A/Y
        sty src+1
        lda #0
        sta n
@1:     jsr setchar
        lda src
        sta ptr
        lda src+1
        sta ptr+1
        ldy #0
:       lda (ptr),y
        jsr wdata
        iny
        cpy #8
        bne :-
        lda src
        clc
        adc #8
        sta src
        bcc :+
        inc src+1
:       inc n
        lda n
        cmp #N
        bne @1
        rts

oldp:   pha                      ; ptr: the place for old character X
        txa
        asl
        asl
        asl
        clc
        adc #<old
        sta ptr
        lda #>old
        adc #0
        sta ptr+1
        pla
        rts

setchar:                         ; the address of character n: $3000 + (CODE1 + n) * 16
        lda n
        asl
        asl
        asl
        asl
        ldy #>($3000 + CODE1 * 16)
addr:   pha                      ; A low, Y high
        tya
        ldx #18
        jsr wreg
        pla
        ldx #19
        jmp wreg
wdata:  stx savex
        ldx #31
        jsr wreg
        ldx savex
        rts
wreg:   stx $D600
:       bit $D600
        bpl :-
        sta $D601
        rts
rdata:  ldx #31
rreg:   stx $D600
:       bit $D600
        bpl :-
        lda $D601
        rts

; TL, TR, BL, BR, horizontal, left and right vertical, the close button. One pixel lines, rounded corners
five:   .byte $00, $00, $00, $18, $20, $20, $20, $20
        .byte $00, $00, $00, $C0, $20, $20, $20, $20
        .byte $20, $20, $20, $18, $00, $00, $00, $00
        .byte $20, $20, $20, $C0, $00, $00, $00, $00
        .byte $00, $00, $00, $FF, $00, $00, $00, $00
        .byte $20, $20, $20, $20, $20, $20, $20, $20
        .byte $20, $20, $20, $20, $20, $20, $20, $20
        .byte $F8, $88, $D8, $A8, $D8, $88, $F8, $00
eight:  .byte $00, $00, $00, $07, $08, $10, $10, $10
        .byte $00, $00, $00, $E0, $10, $08, $08, $08
        .byte $10, $10, $08, $07, $00, $00, $00, $00
        .byte $08, $08, $10, $E0, $00, $00, $00, $00
        .byte $00, $00, $00, $FF, $00, $00, $00, $00
        .byte $10, $10, $10, $10, $10, $10, $10, $10
        .byte $08, $08, $08, $08, $08, $08, $08, $08
        .byte $FF, $81, $A5, $99, $99, $A5, $81, $FF

        .segment "BSS"
n:      .res 1
row:    .res 1
savex:  .res 1
src:    .res 2
old:    .res N * 8
