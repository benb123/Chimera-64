; SPDX-License-Identifier: GPL-3.0-or-later
; screen.s - the screen driver for a standard C64: the scr_ calls in chimera-vt.inc.
;
; The screen: 4 pixel wide characters in text mode, two to a cell, every cell with its own character image. The trick
; is $D018, written once per text row by a raster interrupt, which picks the row's screen matrix as well as its
; character set. There are 5 sets of 6 rows' images each (6 * 40 = 240 characters), and 6 matrices, matrix K having
; in every row the characters K * 40 to K * 40 + 39. So any row of the screen can show any of 30 "slots", and to
; scroll, whole or a region, or to insert or delete lines, is to reorder slotmap: no pixels or screen codes move.
; Only the colour RAM has to follow, and rows of one colour are skipped (tags).
;

        .include "chimera-vt.inc"

        .segment "CODE"

; ---- A character on the screen ----

.macro  drawL                   ; the glyph of X in the left half of the cell at GP
        .repeat 8, I
        ldy #I
        lda (gp),y
        and #$0F
        ora fl+I*256,x
        sta (gp),y
        .endrepeat
.endmacro
.macro  drawLR
        .repeat 8, I
        ldy #I
        lda (gp),y
        ora #$F0
        eor fl+I*256,x
        sta (gp),y
        .endrepeat
.endmacro
.macro  drawR
        .repeat 8, I
        ldy #I
        lda (gp),y
        and #$F0
        ora fr+I*256,x
        sta (gp),y
        .endrepeat
.endmacro
.macro  drawRR
        .repeat 8, I
        ldy #I
        lda (gp),y
        ora #$0F
        eor fr+I*256,x
        sta (gp),y
        .endrepeat
.endmacro

; The character CH at the cursor, in the attributes scr_attr() set, and the cursor on. Carry: it was the last column (the
; cursor stays). The hot path: the 6502 spends most of its time here.
scr_put:
        lda how
        beq sp_narrow
        bmi :+
        jmp wput
:       jmp vput
sp_narrow:
        ldy cx
        lda ch
        sta (tp),y
        tax
        tya
        lsr
        bcc :+
        jmp sp_right
:       adc #CELLS
        sta save
        lda currev
        beq :+
        jmp sp_lr
:       drawL
        jmp sp_ld
sp_lr:  drawLR
sp_ld:  lda curul
        beq :+
        ldy #7
        lda (gp),y
        and #$0F
        ora curul
        and #$F0
        sta t
        lda currev              ; underlined: the last line all on, or reversed all off
        eor t
        and #$F0
        sta t
        lda (gp),y
        and #$0F
        ora t
        sta (gp),y
:
putattl:
        ldy save
        lda (tp),y
        cpx #' '                ; a space leaves the cell's colour to its neighbour
        beq sp_lsp
sp_lcol:
        and #$A0
        ora curL
        jmp sp_cell
sp_lsp: pha
        lda curL
        and #$F0
        beq :+
        pla
        jmp sp_lcol
:       pla
        and #$AF
        jmp sp_cell2

sp_right:
        adc #CELLS-1            ; (carry set)
        sta save
        lda currev
        beq :+
        jmp sp_rr
:       drawR
        jmp sp_rd
sp_rr:  drawRR
sp_rd:  lda curul
        beq :+
        lda currev
        eor #$FF
        and #$0F
        sta t
        ldy #7
        lda (gp),y
        and #$F0
        ora t
        sta (gp),y
:
putattr:
        ldy save
        lda (tp),y
        cpx #' '
        beq sp_rsp
sp_rcol:
        and #$50
        ora curR
        jmp sp_cell
sp_rsp: pha
        lda curR
        and #$F0
        beq :+
        pla
        jmp sp_rcol
:       pla
        and #$5F
        jmp sp_cell2

sp_cell:
        sta (tp),y
        sta (cp),y
        ldx cslot
        lda curcol
        cmp tags,x
        beq sp_adv
        lda #$80
        sta tags,x
        ldx cy
        sta dtag,x
        jmp sp_adv
sp_cell2:
        sta (tp),y

sp_adv: ldx cx
        cpx #79
        beq sp_end                ; (carry set)
        inx
        stx cx
        txa
        lsr
        bcs sp_done
        lda gp
        adc #8
        sta gp
        bcc sp_done
        inc gp+1
sp_done:
        clc
sp_end: rts

; In 40 columns: the character in both halves of its cell, as the font then has a half of it in each
wput:   lda ch
        sta ch2
        asl cx
        jsr scr_put2
        lsr cx
        lda cx
        cmp #40
        bcc :++
        dec cx                  ; the last column: the cursor stays
        lda gp
        sbc #8                  ; (carry set)
        sta gp
        bcs :+
        dec gp+1
:       sec
:       rts

; Two characters, CH and CH2, both halves of the cursor's cell (CX even, at most 76), and the cursor on. About half the
; time of two scr_put(): nothing to read back, one colour.
scr_put2:
        bit how
        bpl :+
        jmp vput2
:
        ldy cx
        lda ch
        sta (tp),y
        tax
        iny
        lda ch2
        sta (tp),y
        .repeat 8, I
        sta .ident(.sprintf("pp%d", I))+1
        .endrepeat
        .repeat 8, I
        ldy #I
        lda fl+I*256,x
.ident(.sprintf("pp%d", I)):
        ora fr+I*256
        eor currev
        sta (gp),y
        .endrepeat
        lda curul
        beq :+
        eor currev
        sta (gp),y              ; (Y is 7)
:
put2att:
        lda cx
        lsr
        adc #CELLS
        tay
        lda ch
        and ch2
        cmp #' '                ; two spaces, or a pair that ANDs to one: see
        beq s2_maybe
s2_col: lda curL
        ora curR
        sta (tp),y
        sta (cp),y
        ldx cslot
        lda curcol
        cmp tags,x
        beq s2_adv
        lda #$80
        sta tags,x
        ldx cy
        sta dtag,x
s2_adv: inc cx
        inc cx
        lda gp
        clc
        adc #8
        sta gp
        bcc :+
        inc gp+1
:       rts
s2_maybe:
        lda ch
        ora ch2
        cmp #' '
        bne s2_col
        lda curL
        and #$F0
        bne s2_col
        lda (tp),y
        and #$0F
        sta (tp),y
        jmp s2_adv

; TP, GB, CP and GP for the cursor's place
scr_setpos:
        ldx cy
        ldy slotmap,x
        sty cslot
        jsr rowptr
        lda recl,y
        sta tp
        lda rech,y
        sta tp+1
scr_setcol:
        jsr half
        lsr
        tax
        lda c8l,x
        clc
        adc gb
        sta gp
        lda c8h,x
        adc gb+1
        sta gp+1
        rts

; The cursor's column in halves of a cell
half:   lda cx
        ldx wide
        beq :+
        asl
:       rts

; GB and CP for row X and slot Y
rowptr: bit how
        bpl :+
        jmp vrowptr
:       lda rcoll,x
        sta cp
        lda rcolh,x
        sta cp+1
        lda glyl,y
        sta gb
        lda glyh,y
        sta gb+1
        rts

; ---- Drawing from records ----

; Cells RC to RC1 of the row GB and CP are for, from the record at RP
render: bit how
        bpl :+
        jmp vrender
:       ldx rc
        lda c8l,x
        clc
        adc gb
        sta wp
        lda c8h,x
        adc gb+1
        sta wp+1
rcell:  lda rc
        tax
        clc
        adc #CELLS
        tay
        lda (rp),y
        sta (cp),y
        sta save
        lsr
        lsr
        lsr
        lsr
        and #3
        tay
        lda revs,y
        sta t
        txa
        asl
        tay
        lda (rp),y
        tax
        iny
        lda (rp),y
        .repeat 8, I
        sta .ident(.sprintf("rr%d", I))+1
        .endrepeat
        .repeat 8, I
        ldy #I
        lda fl+I*256,x
.ident(.sprintf("rr%d", I)):
        ora fr+I*256
        eor t
        sta (wp),y
        .endrepeat
        lda save                ; underlined?
        and #$C0
        beq rnoul
        ldx #0
        asl
        bcc :+
        ldx #$0F
:       asl
        txa
        bcc :+
        ora #$F0
:       sta t2                  ; those halves on, or off if reversed
        eor #$FF
        and (wp),y
        sta save
        lda t
        eor #$FF
        and t2
        ora save
        sta (wp),y
rnoul:  lda wp
        clc
        adc #8
        sta wp
        bcc :+
        inc wp+1
:       ldx rc
        inc rc
        cpx rc1
        bcs :+
        jmp rcell
:       rts

; Row X, all of it, from the record at RP. Keeps X.
rendrow:
        stx cnt
        lda #$80                ; (its colours may be another row's)
        sta dtag,x
        ldy slotmap,x
        jsr rowptr
        lda #0
        sta rc
        lda #39
        sta rc1
        jsr render
        ldx cnt
        rts

; Every row from its own record
scr_redraw:
        ldx #0
:       jsr rowrec
        jsr rendrow
        inx
        cpx #ROWS
        bne :-
        jmp scr_setpos

rowrec: ldy slotmap,x           ; RP: row X's record
        lda recl,y
        sta rp
        lda rech,y
        sta rp+1
        rts

; ---- Slots ----

; Slot Y erased. Keeps Y.
clrslot:
        lda ecell
        and #$0F
        sta tags,y
        bit how
        bpl :+
        jmp csrec
:       lda hasreu
        bne :+
        jmp cscpu
:
        lda efill               ; two DMAs of 160 from one address, a 0 or an $FF
        and #1
        sta $DF04
        lda #0
        sta $DF05
        sta $DF06
        sta $DF08
        lda glyl,y
        sta $DF02
        lda glyh,y
        sta $DF03
        lda #160
        sta $DF07
        lda #$40
        sta $DF0A
        ldx #$91
        jsr dma
        lda #160                ; (the C64 address has moved on)
        sta $DF07
        jsr dma
        lda #0
        sta $DF0A
        jmp csrec
cscpu:   ldx glyh,y              ; where each 40 bytes start
        lda glyl,y
        clc
        .repeat 8, I
        sta .ident(.sprintf("cs%d", I))+1
        stx .ident(.sprintf("cs%d", I))+2
        .if I < 7
        adc #40
        bcc :+
        inx
        clc
:
        .endif
        .endrepeat
        lda efill
        ldx #39
csfill:
        .repeat 8, I
.ident(.sprintf("cs%d", I)):
        sta $FFFF,x
        .endrepeat
        dex
        bpl csfill
csrec:   lda recl,y
        sta cr0+1
        sta cr2+1
        ora #40
        sta cr1+1
        lda recl,y
        ora #CELLS
        sta cr2+1
        lda rech,y
        sta cr0+2
        sta cr1+2
        sta cr2+2
        lda #' '
        ldx #39
cr0:    sta $FFFF,x
cr1:    sta $FFFF,x
        dex
        bpl cr0
        lda ecell
        ldx #39
cr2:    sta $FFFF,x
        dex
        bpl cr2
        rts

; Rows ROWT to ROWB show their slots
refresh:
        ldx rowt
        dex
:       inx
        ldy slotmap,x
        lda sd018,y
        sta d018t,x
        cpx rowb
        bcc :-
        bit how
        bpl :+
        jmp vrefresh
:       ldx rowt
@row:   ldy slotmap,x
        lda tags,y
        bmi @copy
        cmp dtag,x
        bne @copy
        jmp @next
@copy:  sta dtag,x
        lda hasreu
        bne @reu
        lda recl,y
        ora #CELLS
        sta @from+1
        lda rech,y
        sta @from+2
        lda rcoll,x
        clc
        adc #CELLS
        sta @to+1
        lda rcolh,x
        adc #0
        sta @to+2
        ldy #39
@from:  lda $FFFF,y
@to:    sta $FFFF,y
        dey
        bpl @from
@next:  cpx rowb
        inx
        bcs :+
        jmp @row
:       rts
@reu:   lda recl,y              ; to the REU and back
        ora #CELLS
        sta $DF02
        lda rech,y
        sta $DF03
        lda #$90
        jsr @dma
        lda rcoll,x
        clc
        adc #CELLS
        sta $DF02
        lda rcolh,x
        adc #0
        sta $DF03
        lda #$91
        jsr @dma
        jmp @next
@dma:   ldy #$80
        sty $DF04
        ldy #0
        sty $DF05
        sty $DF06
        sty $DF08
        ldy #40
        sty $DF07
        stx save
        tax
        jsr dma40
        ldx save
        rts

; STOP to SBOT up a line, an empty one at the bottom: built out of sight in a spare slot, the top one's the next spare
scr_up:
        lda stop
        ora alt
        bne @nohist
        lda sbot
        cmp #ROWS-1
        bne @nohist
        ldy slotmap
        jsr histadd
@nohist:
        ldy slotmap+25
        jsr clrslot
        ldx stop
        stx rowt
        lda slotmap,x
        sta slotmap+25
@up:    cpx sbot
        beq :+
        lda slotmap+1,x
        sta slotmap,x
        inx
        bne @up
:       tya
        sta slotmap,x
        stx rowb
        lda #1
        sta vop
        jmp refresh

; And down
scr_down:
        ldy slotmap+25
        jsr clrslot
        ldx sbot
        stx rowb
        lda slotmap,x
        sta slotmap+25
:       cpx stop
        beq :+
        lda slotmap-1,x
        sta slotmap,x
        dex
        bpl :-
:       tya
        sta slotmap,x
        stx rowt
        lda #2
        sta vop
        jmp refresh

; ---- Erasing ----

; Row X, all of it. Keeps X.
scr_clrrow:
        stx cnt
        ldy slotmap,x
        jsr clrslot
        ldx cnt
        stx rowt
        stx rowb
        lda #3
        sta vop
        jsr refresh
        ldx cnt
        rts

; The cursor's row, columns RA to RB
scr_erase:
        lda wide
        beq :+
        asl ra
        sec
        rol rb
:
        lda tp
        sta rp
        lda tp+1
        sta rp+1
        lda ra
        lsr
        sta rc
@cell:  lda rc
        asl
        tay
        lda (tp),y              ; blank already?
        cmp #' '
        bne @do
        iny
        lda (tp),y
        cmp #' '
        bne @do
        lda rc
        clc
        adc #CELLS
        tay
        lda (tp),y
        and #$F0
        ora efill
        beq @next
@do:    lda rc                  ; which halves
        asl
        ldx #0
        cmp ra
        bcc :+
        ldx #$50
:       ora #1
        cmp rb
        beq :+
        bcs @store              ; RB is the left one
:       stx t
        lda t
        ora #$A0
        tax
@store: stx t2
        lda rc
        asl
        tay
        lda #' '
        cpx #$A0                ; the right one only?
        beq :+
        sta (tp),y
:       cpx #$50
        beq :+
        iny
        sta (tp),y
:       lda rc
        clc
        adc #CELLS
        tay
        lda t2
        eor #$FF
        and #$F0
        ora #$0F
        and (tp),y
        ldx efill
        beq @bits
        and #$F0
        sta t
        lda ecell               ; its colour, and reversed where erased
        and #$0F
        ora t
        sta t
        lda t2
        and #$30
        ora t
@bits:  sta (tp),y
        and #$0F
        ldx cslot
        cmp tags,x
        beq :+
        lda #$80
        sta tags,x
        ldx cy
        sta dtag,x
:       lda rc
        pha
        sta rc1
        jsr render
        pla
        sta rc
@next:  lda rc
        asl
        ora #1
        cmp rb
        bcs @done
        inc rc
        jmp @cell
@done:  rts

; ---- Insert and delete characters: the row unpacked, moved, packed ----

unpack: ldx #0
@cell:  txa
        lsr
        clc
        adc #CELLS
        tay
        lda (tp),y
        sta t
        and #$5F
        sta attrs,x
        lda t
        and #$A0
        lsr
        sta t2
        lda t
        and #$0F
        ora t2
        sta attrs+1,x
        inx
        inx
        cpx #80
        bne @cell
        rts

pack:   ldx #0
@cell:  lda attrs+1,x
        and #$50
        asl
        sta t
        lda attrs,x
        and #$50
        ora t
        sta t
        txa                     ; the colour: the left character's, unless that's a space
        tay
        lda (tp),y
        cmp #' '
        bne @left
        lda attrs,x
        and #$50
        bne @left
        lda attrs+1,x
        jmp :+
@left:  lda attrs,x
:       and #$0F
        ora t
        sta t
        txa
        lsr
        clc
        adc #CELLS
        tay
        lda t
        sta (tp),y
        inx
        inx
        cpx #80
        bne @cell
        ldx cslot
        lda #$80
        sta tags,x
        ldx cy
        sta dtag,x
        lda cx
        lsr
        sta rc
        lda #39
        sta rc1
        lda tp
        sta rp
        lda tp+1
        sta rp+1
        jmp render

; A of them, at the cursor
scr_insch:
        ldx wide
        beq insch
        jsr twice
        jsr insch
        lsr cx
        rts
twice:  cmp #40                 ; in 40 columns: A and CX in halves
        bcc :+
        lda #40
:       asl
        asl cx
        rts
insch:  sta cnt
        jsr unpack
        ldy #79
@move:  tya
        sec
        sbc cnt
        bcc @blank
        cmp cx
        bcc @blank
        tax
        lda attrs,x
        sta attrs,y
        sty t
        tay
        txa
        tay
        lda (tp),y
        ldy t
        jmp @put
@blank: lda ecell
        and #$1F
        sta attrs,y
        lda #' '
@put:   sta (tp),y
        cpy cx
        beq @done
        dey
        bpl @move
@done:  jmp pack

scr_delch:
        ldx wide
        beq delch
        jsr twice
        jsr delch
        lsr cx
        rts
delch:  sta cnt
        jsr unpack
        ldy cx
@move:  tya
        clc
        adc cnt
        bcs @blank
        cmp #80
        bcs @blank
        tax
        lda attrs,x
        sta attrs,y
        sty t
        txa
        tay
        lda (tp),y
        ldy t
        jmp @put
@blank: lda ecell
        and #$1F
        sta attrs,y
        lda #' '
@put:   sta (tp),y
        iny
        cpy #80
        bne @move
        jmp pack

; ---- The whole screen ----

; The screen full of the character A
scr_fill:
        sta ch
        ldx #0
@row:   ldy slotmap,x
        stx cnt
        jsr clrslot
        ldx cnt
        jsr rowrec
        lda ch
        ldy #79
:       sta (rp),y
        dey
        bpl :-
        jsr rendrow
        inx
        cpx #ROWS
        bne @row
        rts

; Every character reversed or back (DECSCNM; SCRREV is changed already)
scr_invert:
        ldx #ROWS-1
@row:   jsr rowrec
        ldy #CELLS+39
:       lda (rp),y
        eor #$30
        sta (rp),y
        dey
        cpy #CELLS
        bcs :-
        jsr rendrow
        dex
        bpl @row
        rts

; The screen put away for the alternate one, and back (one copy)
scr_save:
        ldx #0
@out:   jsr altadr
        ldy #119
:       lda (rp),y
        sta (wp),y
        dey
        bpl :-
        inx
        cpx #ROWS
        bne @out
        rts
scr_restore:
        ldx #0
@in:    jsr altadr
        ldy #119
:       lda (wp),y
        sta (rp),y
        dey
        bpl :-
        ldy slotmap,x
        lda #$80
        sta tags,y
        jsr rendrow
        inx
        cpx #ROWS
        bne @in
        rts
altadr: jsr rowrec              ; row X's record at RP, its copy at WP
        txa
        lsr
        php
        clc
        adc #>ALTSAVE
        sta wp+1
        plp
        lda #0
        ror
        sta wp
        rts

; ---- Attributes and the cursor ----

; What to write with, from the attributes. A cell has one colour, on black: a background is a reversed character in the
; background's colour
scr_attr:
        ldx bg                  ; erased: the background only
        lda scrrev
        beq :+
        lda #$FF
:       cpx #0
        beq :+
        lda #$FF
:       sta efill
        and #$30
        ora cmapb,x
        sta ecell
        ldx fg
        lda bold
        beq :+
        txa
        ora #8
        tax
:       ldy bg
        lda rev
        beq :+
        txa                     ; swapped
        sty t
        ldx t
        tay
:       lda #0
        cpy #0
        beq @black
        lda #$FF
        ldx cmapb,y
        jmp @set
@black: ldy cmapf,x
        pha
        tya
        tax
        pla
@set:   stx curcol
        ldy scrrev
        beq :+
        eor #$FF
:       sta currev
        and #$10
        sta t
        lda curul
        and #$40
        ora t
        sta t
        ora curcol
        sta curL
        asl t
        lda t
        ora curcol
        sta curR
        rts

; The cursor: a sprite
scr_cursor:
        bit how
        bpl :+
        jmp vcursor
:
        lda curvis
        beq @off
        lda hview
        ora hview+1
        ora menuon
        bne @off
        lda frame
        and #$20
        bne @off
        lda cy
        asl
        asl
        asl
        adc #50
        sta $D001
        lda #0
        sta t
        jsr half
        asl
        asl
        rol t
        adc #24
        sta $D000
        lda t
        adc #0
        sta $D010
        jsr half                ; behind the text, but in front of a reversed character
        lsr
        php
        clc
        adc #CELLS
        tay
        lda (tp),y
        plp
        bcc :+
        lsr
:       ldx #1
        and #$10
        beq :+
        dex
:       stx $D01B
        lda #1
        sta $D015
        rts
@off:   lda #0
        sta $D015
        rts

; ---- 40 columns or 80 ----

; The other width: the font, what is on the screen (the left 40 columns stay) and the main screen under the alternate one
scr_width:
        bit how
        bpl :+
        jsr vleave
:       lda #0
        sta $D015
        sta wrapn
        jsr swapfont
        lda wide
        eor #1
        sta wide
        sta $D01D               ; the cursor twice as wide
        sta how
        bne :+
        lda board               ; 80 columns: the board's, if it has them
        beq :+
        jsr venter
:
        ldx #79
        lda wide
        beq :+
        ldx #39
:       stx lastcol
        cpx cx
        bcs :+
        stx cx
:       cpx sv                  ; (DECSC's CX)
        bcs :+
        stx sv
:       jsr recwide
        ldx #0
@row:   stx num
        lda alt
        beq :+
        jsr altadr
        lda wp
        sta rp
        lda wp+1
        sta rp+1
        jsr convback
        ldx num
:       jsr rowrec
        lda #$80
        sta tags,y
        jsr convback
        ldx num
        jsr rendrow
        inx
        cpx #ROWS
        bne @row
        jmp scr_setpos

; Every slot's record: of this width
recwide:
        ldy #29
:       lda recl,y
        sta rp
        lda rech,y
        sta rp+1
        sty t
        ldy #RECWIDE
        lda wide
        sta (rp),y
        ldy t
        dey
        bpl :-
        rts

; The record at RP to this width, in place
convback:
        jsr conv
        ldy #RECWIDE
:       lda conved,y
        sta (rp),y
        dey
        bpl :-
        rts

; The record at RP, of the other width, to CONVED in this one
conv:   lda wide
        sta conved+RECWIDE
        beq @narrow
        ldx #39                 ; a character and its half of the cell's byte: a cell of its own
@wide:  txa
        tay
        lda (rp),y
        pha
        txa
        asl
        tay
        pla
        sta conved,y
        sta conved+1,y
        txa
        lsr
        php
        clc
        adc #CELLS
        tay
        lda (rp),y
        plp
        sta t
        and #$0F
        sta t2
        lda t
        bcc :+
        lsr
:       and #$50
        sta t
        asl
        ora t
        ora t2
        sta conved+CELLS,x
        dex
        bpl @wide
        rts
@narrow:
        ldx #39
:       lda #' '
        sta conved+40,x
        lda ecell
        sta conved+CELLS,x
        dex
        bpl :-
        ldx #19
@pair:  txa
        asl
        asl
        tay
        lda (rp),y
        sta ra
        iny
        iny
        lda (rp),y
        sta rb
        txa
        asl
        tay
        lda ra
        sta conved,y
        lda rb
        sta conved+1,y
        tya
        clc
        adc #CELLS
        tay
        lda (rp),y
        sta t
        iny
        lda (rp),y
        sta t2
        lda t                   ; the colour: the left one's, unless that's a plain space
        and #$50
        sta rb
        bne @left
        lda ra
        cmp #' '
        bne @left
        lda t2
        .byte $2C
@left:  lda t
        and #$0F
        ora rb
        sta rb
        lda t2
        and #$A0
        ora rb
        sta conved+CELLS,x
        dex
        bpl @pair
        rts

; The font at $3000 and the one under the I/O change places, 4 bytes at a time: the interrupt has to wait for each
swapfont:
        lda #$30
        sta @a0+2
        sta @a1+2
        lda #$D0
        sta @b0+2
        sta @b1+2
        ldx #0
@some:  ldy #4
        sei
        lda #$34
        sta $01
@a0:    lda $3000,x
        sta save
@b0:    lda $D000,x
@a1:    sta $3000,x
        lda save
@b1:    sta $D000,x
        inx
        dey
        bne @a0
        lda #$35
        sta $01
        cli
        cpx #0
        bne @some
        inc @a0+2
        inc @a1+2
        inc @b0+2
        inc @b1+2
        lda @a0+2
        cmp #$40
        bne @some
        rts

        .segment "INIT"
; The 40 columns' font to the RAM under the I/O: the C64's own characters, and the others twice as wide. Interrupts off.
; As for 80: a page for each row, but with the character's left half in the first 8 and its right half in the others.
widefont:
        lda #$33                ; the character ROM; writing goes to the RAM
        sta $01
        lda #0
        sta ch
@char:  ldx ch
        lda widemap,x
        bpl @rom
        cmp #$FF
        beq @twice
        and #$7F                ; one of ours
        asl
        asl
        asl
        adc #<wideown
        sta sp1
        lda #>wideown
        adc #0
        sta sp1+1
        bne @copy
@rom:   sta sp1                 ; $D800 + 8 * the screen code: upper and lower case
        lda #0
        sta sp1+1
        asl sp1
        rol sp1+1
        asl sp1
        rol sp1+1
        asl sp1
        rol sp1+1
        lda sp1+1
        ora #$D8
        sta sp1+1
@copy:  ldy #7
:       lda (sp1),y
        sta t,y                 ; (T: see below)
        dey
        bpl :-
        bmi @put
@twice: .repeat 8, I
        ldy fr+I*256,x
        lda twicetab,y
        sta t+I
        .endrepeat
@put:   .repeat 8, I
        lda t+I
        and #$F0
        sta $D000+I*256,x
        lda t+I
        and #$0F
        sta $D800+I*256,x
        .endrepeat
        inc ch
        beq :+
        jmp @char
:       lda #$35
        sta $01
        rts
twicetab: .byte $00, $03, $0C, $0F, $30, $33, $3C, $3F, $C0, $C3, $CC, $CF, $F0, $F3, $FC, $FF
        .include "wide.inc"

        .segment "RODATA"
; The slots: 6 to a character set. $D018: the matrix (10 + slot mod 6) and the set
sd018:  .repeat 30, S
        .byte ((10 + S .mod 6) << 4) | ((S / 6) << 1)
        .endrepeat
glyl:   .repeat 30, S
        .byte <(SETS + (S / 6) * 2048 + (S .mod 6) * 320)
        .endrepeat
glyh:   .repeat 30, S
        .byte >(SETS + (S / 6) * 2048 + (S .mod 6) * 320)
        .endrepeat
recl:   .repeat 30, S
        .byte <(RECS + S * 128)
        .endrepeat
rech:   .repeat 30, S
        .byte >(RECS + S * 128)
        .endrepeat
rcoll:  .repeat 25, R
        .byte <($D800 + R * 40 - CELLS)
        .endrepeat
rcolh:  .repeat 25, R
        .byte >($D800 + R * 40 - CELLS)
        .endrepeat
c8l:    .repeat 40, C
        .byte <(C * 8)
        .endrepeat
c8h:    .repeat 40, C
        .byte >(C * 8)
        .endrepeat
revs:   .byte $00, $F0, $0F, $FF
; ANSI's 16 colours, as text and as a background
cmapf:  .byte 11, 2, 5, 8, 6, 4, 3, 15, 12, 10, 13, 7, 14, 4, 3, 1
cmapb:  .byte 15, 2, 5, 8, 6, 4, 3, 15, 11, 10, 13, 7, 14, 4, 3, 1

        .include "font.inc"
