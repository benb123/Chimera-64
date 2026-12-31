; SPDX-License-Identifier: GPL-3.0-or-later
; The REU at $DF00 with an EasyFlash cartridge (the options menu's F1, !df00 reu): are its registers there, and does its DMA
; see the cartridge's ROM? Load and run it in BASIC with an EasyFlash cartridge attached that ends there (eftest.crt).
; Build: cl65 -t c64 -C ../c64-asm.cfg efreu.s -o efreu.prg
;
;   1 the registers: what isn't used in $DF09 / $DF0A reads as 1 (the cartridge's RAM would give back the 0 written)
;   2 the cartridge: $8000 isn't the RAM below it (filled with $5A) in banks 0-3
;   3 16KB of ROM (ROML, ROMH) of banks 0-3 stashed in the REU by DMA, fetched to $4000, compared with the CPU's reads
;   4 the four banks' copies still in the REU, after all the switching: their sums
;
; Prints PASS, or FAIL and the check, the bank, the address, what was wanted and got. $D7FF: 0 passed, 1 failed.
CHROUT = $FFD2
PTR = $FB
DST = $FD

        .segment "EXEHDR"
        .word basic_end
        .word 10
        .byte $9E, "2061", 0     ; 10 SYS2061
basic_end:
        .word 0

        .segment "CODE"

        lda #0
        sta bank
        sei
        lda #$04                ; the cartridge off: RAM at $8000
        sta $DE02
        ldx #1                  ; ---- 1 ----
        stx check
        lda #0
        sta $DF09
        sta $DF0A
        lda $DF09
        and #$1F
        ldy #$1F
        jsr same
        lda $DF0A
        and #$3F
        ldy #$3F
        jsr same
        lda #$80                ; RAM $8000-$BFFF = $5A (below BASIC too)
        sta PTR+1
        ldy #0
        sty PTR
        ldx #$40
        lda #$5A
@fill:  sta (PTR),y
        iny
        bne @fill
        inc PTR+1
        dex
        bne @fill

@bank:  lda #2                  ; ---- 2 ----
        sta check
        lda bank
        sta $DE00
        lda #$07                ; 16K: ROML, ROMH
        sta $DE02
        ldy #0
@rom:   lda $8000,y
        cmp #$5A
        bne @isrom
        iny
        bne @rom
        ldy #$FF
        jsr differ              ; 256 bytes of $5A: RAM
@isrom: lda #3                  ; ---- 3 ----
        sta check
        ldx #$80                ; $8000 -> the REU
        ldy #$B0
        jsr dma
        ldx #$40                ; the REU -> $4000
        ldy #$B1
        jsr dma
        lda #0
        sta PTR
        sta DST
        sta sum
        lda #$80
        sta PTR+1
        lda #$40
        sta DST+1
        ldy #0
@cmp:   lda (PTR),y
        sta want
        lda (DST),y
        cmp want
        beq @ok
        sta got
        jmp bad
@ok:    clc
        adc sum
        sta sum
        iny
        bne @cmp
        inc PTR+1
        inc DST+1
        lda DST+1
        bpl @cmp
        ldx bank
        lda sum
        sta sums,x
        inc bank
        lda bank
        cmp #4
        bne @bank

        lda #4                  ; ---- 4 ----
        sta check
        sta $DE02               ; the cartridge off
        lda #0
        sta bank
@again: ldx #$40
        ldy #$B1
        jsr dma
        lda #0
        sta DST
        sta sum
        lda #$40
        sta DST+1
        ldy #0
@add:   lda (DST),y
        clc
        adc sum
        sta sum
        iny
        bne @add
        inc DST+1
        lda DST+1
        bpl @add
        ldx bank
        ldy sums,x
        lda sum
        jsr same
        inc bank
        lda bank
        cmp #4
        bne @again
        lda #<passed
        ldy #>passed
        ldx #0
        jmp done

same:   sty want                ; A must be Y
        cmp want
        beq same_r
differ: sty want
        sta got
        pla
        pla
        jmp bad
same_r: rts

; 16KB, REU address bank * $10000 + $1234. X: the C64 page, Y: the command
dma:    lda #0
        sta $DF02
        stx $DF03
        lda #$34
        sta $DF04
        lda #$12
        sta $DF05
        lda bank
        sta $DF06
        lda #0
        sta $DF07
        lda #$40
        sta $DF08
        lda #0
        sta $DF09
        sta $DF0A
        sty $DF01
        rts

bad:    lda #<failed
        ldy #>failed
        ldx #1
done:   stx result
        ldx #$04
        stx $DE02
        cli
        sta PTR
        sty PTR+1
        jsr print
        lda result
        beq @end
        lda check
        jsr hex
        lda bank
        jsr hex
        lda DST+1
        jsr hex
        lda want
        jsr hex
        lda got
        jsr hex
@end:   lda #13
        jsr CHROUT
        lda result
        sta $D7FF
        rts
print:  ldy #0
@l:     lda (PTR),y
        beq @r
        jsr CHROUT
        iny
        bne @l
@r:     rts
hex:    pha
        lda #' '
        jsr CHROUT
        pla
        pha
        lsr
        lsr
        lsr
        lsr
        jsr @d
        pla
        and #15
@d:     cmp #10
        bcc @n
        adc #6
@n:     adc #'0'
        jmp CHROUT
passed: .byte 13, "EFREU PASS", 0
failed: .byte 13, "EFREU FAIL: CHECK BANK PAGE WANT GOT", 0
check:  .byte 0
bank:   .byte 0
want:   .byte 0
got:    .byte 0
sum:    .byte 0
result: .byte 0
sums:   .res 4
