; SPDX-License-Identifier: GPL-3.0-or-later
; vt100.s - the core: VT100 / ANSI X3.64, from bytes to a cursor, attributes and calls to the screen driver.
;
; It knows nothing of the VIC, the REU, the ACIA or the keyboard, so another display (Chimera-64's accelerated ones)
; needs only the scr_ calls (the list, with what they take, is in chimera-vt.inc). In: emit(), a byte at a time. Out:
; send(), for the reports.

        .include "chimera-vt.inc"

        .segment "CODE"

; ---- Characters coming in ----

; RXN bytes from the receive buffer, at RXR (all in one page; RXR's low byte moves on, 0 at its end). Runs of plain text
; go by the pair where they can.
emitn:  lda state
        ora acs
        ora conceal
        ora insmode
        ora wrapn
        ora wide                ; (40 columns: a character fills a cell)
        bne @one
        lda cx
        lsr
        bcs @one
        cmp #39                 ; (the last cell: the wrapping)
        bcs @one
        lda rxn
        cmp #2
        bcc @one
        ldy #1
        lda (rxr),y
        cmp #$20
        bcc @one
        cmp #$7F
        bcs @one
        sta ch2
        dey
        lda (rxr),y
        cmp #$20
        bcc @one
        cmp #$7F
        bcs @one
        sta ch
        inc rxr
        inc rxr
        lda ch2
        sta lastch
        jsr scr_put2
        dec rxn
        dec rxn
        bne emitn
        rts
@one:   ldy #0
        lda (rxr),y
        inc rxr
        jsr emit
        dec rxn
        bne emitn
        rts

; A string at SP1, up to a 0, as if it came in
emits:  ldy #0
        lda (sp1),y
        beq @done
        inc sp1
        bne :+
        inc sp1+1
:       jsr emit
        jmp emits
@done:  rts

S_ESC   = 1
S_CSI   = 2
S_STR   = 3                     ; OSC, DCS, ...: skipped
S_G0    = 4
S_G1    = 5
S_HASH  = 6
S_UTF   = 7
S_SKIP  = 8                     ; one character to skip

emit:   ldx state
        bne @other
@ground:
        cmp #$20
        bcc ctrl
        cmp #$7F
        bcs @high
        ldx acs
        bne @acs
        jmp putc
@acs:   cmp #$5F
        bcc @put
        tax
        lda acstab-$5F,x
@put:   jmp putc
@high:  beq @done               ; DEL
        ldx utf8
        beq @put
        jmp utfstart
@other: cpx #S_UTF
        bne :+
        jmp utfnext
:       cmp #$20
        bcs @seq
        cpx #S_STR
        beq @str
        cmp #$1B                ; the control characters work inside sequences too
        beq @esc
        cmp #$18                ; CAN and SUB end them
        beq @end
        cmp #$1A
        beq @end
        jmp ctrl
@str:   cmp #7
        beq @end
        cmp #$1B
        bne @done
@esc:   lda #S_ESC
        sta state
        rts
@end:   lda #0
        sta state
@done:  rts
@seq:   dex                     ; S_ESC to S_SKIP
        pha
        txa
        asl
        tax
        lda seqtab+1,x
        sta @go+2
        lda seqtab,x
        sta @go+1
        pla
@go:    jmp $FFFF

ctrl:   asl
        tax
        lda ctrltab+1,x
        beq @no
        sta @go+2
        lda ctrltab,x
        sta @go+1
@go:    jmp $FFFF
@no:    rts

c_enq:  ldp sp1, s_ident
        jmp sends
c_bel:  lda #$11
        sta $D404
        lda #5
        sta bellc
        rts
c_bs:   lda #0
        sta wrapn
        lda cx
        beq :+
        dec cx
        jmp scr_setcol
:       rts
c_tab:  ldx cx
@find:  cpx lastcol
        beq @at
        inx
        lda tabs,x
        beq @find
@at:    stx cx
        jmp scr_setcol
c_cr:   lda #0
        sta cx
        sta wrapn
        jmp scr_setcol
c_so:   lda #1
        .byte $2C
c_si:   lda #0
        sta gl
setacs: ldx gl
        lda gset,x
        sta acs
        rts
c_esc:  lda #S_ESC
        sta state
        rts
c_lf:   lda lnm
        beq index
        jsr c_cr
index:  lda #0
        sta wrapn
        lda cy
        cmp sbot
        beq @scroll
        cmp #ROWS-1
        bcs @no
        inc cy
        jmp scr_setpos
@scroll:
        jsr scr_up
        jmp scr_setpos
@no:    rts
rindex: lda #0
        sta wrapn
        lda cy
        cmp stop
        beq @scroll
        cmp #0
        beq @no
        dec cy
        jmp scr_setpos
@scroll:
        jsr scr_down
        jmp scr_setpos
@no:    rts

; ---- UTF-8 ----

utfstart:
        ldx #0
        stx uh
        stx ubig
        cmp #$C0
        bcc @bad
        cmp #$E0
        bcs @three
        and #$1F
        ldx #1
        bne @go
@three: cmp #$F0
        bcs @four
        and #$0F
        ldx #2
        bne @go
@four:  cmp #$F8
        bcs @bad
        inc ubig
        ldx #3
@go:    sta ul
        stx ucnt
        lda #S_UTF
        sta state
        rts
@bad:   lda #$FE
        jmp putc

utfnext:
        tax
        and #$C0
        cmp #$80
        beq @ok
        lda #0                  ; cut short: this one starts afresh
        sta state
        txa
        jmp emit
@ok:    txa
        asl
        asl                     ; its 6 bits on top
        ldx #6
:       asl
        rol ul
        rol uh
        dex
        bne :-
        dec ucnt
        beq @all
        rts
@all:   lda #0
        sta state
        lda ubig
        beq :+
        jmp @wide
:       lda uh
        bne @n0
        lda ul
        cmp #$A0
        bcc @none
        tax
        lda ulatin-$A0,x
        jmp putc
@n0:    cmp #1
        bne @n1
        ldx ul
        bmi @blob
        lda uexta,x
        jmp putc
@n1:    cmp #3                  ; combining accents
        bne @n3
        lda ul
        cmp #$70
        bcs @list
@none:  rts
@n3:    cmp #$20
        bne @n20
        lda ul
        cmp #$10
        bcs :+
        cmp #$0B
        bcs @none               ; no width
        lda #' '
        jmp putc
:       cmp #$40
        bcs @list
        tax
        lda u20-$10,x
        jmp putc
@n20:   cmp #$25
        bne @n25
        ldx ul
        lda u25,x
        jmp putc
@n25:   cmp #$28                ; Braille: spinners
        bne @n28
        lda #':'
        jmp putc
@n28:   cmp #$FE                ; variation selectors
        bne @n29
        lda ul
        cmp #$10
        bcc @none
@n29:   lda uh
        cmp #$2E
        bcc @list
        cmp #$D8
        bcc @wide               ; two columns each
@list:  ldx #NUREST-1
        lda ul
@look:  cmp urestl,x
        bne :+
        ldy uh
        tya
        cmp uresth,x
        beq @found
        lda ul
:       dex
        bpl @look
@blob:  lda #$FE
        jmp putc
@found: lda urestc,x
        jmp putc
@wide:  lda #$FE
        jsr putc
        lda #$FE
        jmp putc

; ---- A character: wrapping, insert mode ----

pwrap:  jsr c_cr
        jsr index
        jmp putc1
pins:   lda #1
        jsr scr_insch
        jmp putc2

putc:   ldx conceal
        beq :+
        lda #' '
:       sta ch
        sta lastch
        lda wrapn
        bne pwrap
putc1:  lda insmode
        bne pins
putc2:  jsr scr_put
        bcc :+
        lda awrap
        sta wrapn
:       rts

; ---- Escape sequences ----

e_esc:  ldx #0
        stx state
        ldx #NESC-1
:       cmp escch,x
        beq :+
        dex
        bpl :-
        cmp #$20                ; with one more character
        bcc @no
        cmp #$30
        bcs @no
        lda #S_SKIP
        sta state
@no:    rts
:       lda escl,x
        sta @go+1
        lda esch,x
        sta @go+2
@go:    jmp $FFFF

x_csi:  lda #0
        ldx #4                  ; (each ; clears its own: this is for what isn't sent)
:       sta par,x
        sta parl,x
        dex
        bpl :-
        sta npar
        sta priv
        sta inter
        lda #S_CSI
        bne setst
x_str:  lda #S_STR
        bne setst
x_g0:   lda #S_G0
        bne setst
x_g1:   lda #S_G1
        bne setst
x_hash: lda #S_HASH
setst:  sta state
        rts
x_nel:  jsr c_cr
        jmp index
x_hts:  ldx cx
        lda #1
        sta tabs,x
        rts

g_g0:   ldx #0
        .byte $2C
g_g1:   ldx #1
        ldy #0
        cmp #'0'
        bne :+
        iny
:       tya
        sta gset,x
        lda #0
        sta state
        jmp setacs
g_str:  rts
g_skip: lda #0
        sta state
        rts
g_hash: ldx #0
        stx state
        cmp #'8'                ; DECALN: the screen full of E
        beq :+
        rts
:       jsr margins
        lda #'E'
        jsr scr_fill
        jmp homecur

margins:
        lda #0
        sta stop
        lda #ROWS-1
        sta sbot
        rts

g_csi:  cmp #$40
        bcs @final
        cmp #$3C
        bcs @priv
        cmp #$3A
        bcs @next               ; ; and :
        cmp #$30
        bcc @inter
        and #$0F
        sta t
        ldx npar
        lda parl,x              ; the same without the limit, modulo 256: tells the big ones apart
        asl
        sta t2
        asl
        asl
        clc
        adc t2
        clc
        adc t
        sta parl,x
        lda par,x
        cmp #25
        bcs @big
        asl
        sta t2
        asl
        asl
        adc t2
        adc t
        bcc :+
@big:   lda #255
:       sta par,x
        rts
@next:  lda npar
        cmp #15
        bcs :+
        inc npar
        tax
        lda #0
        sta par+1,x
        sta parl+1,x
:       rts
@priv:  sta priv
        rts
@inter: sta inter
        rts
@final: ldx #0
        stx state
        ldx inter
        beq :+
        cmp #'p'                ; DECSTR (! p): the rest aren't ours
        bne @no
        cpx #'!'
        bne @no
        jmp softres
:       ldx priv
        beq @ansi
        cpx #'?'
        bne @no                 ; (> and =: reports and settings of xterm's)
        cmp #'h'
        beq @dec
        cmp #'l'
        beq @dec
        cmp #'J'
        beq @ansi
        cmp #'K'
        beq @ansi
@no:    rts
@dec:   jmp decmode
@ansi:  ldx #NCSI-1
:       cmp csich,x
        beq :+
        dex
        bpl :-
        rts
:       lda csil,x
        sta @go+1
        lda csih,x
        sta @go+2
        ldx par                 ; most take a count: X, at least 1
        bne :+
        inx
:
@go:    jmp $FFFF

; Moves. Up and down stop at the scroll region's edge, if they start inside it
v_cuu:  stx t
        lda #0
        ldy cy
        cpy stop
        bcc :+
        lda stop
:       sta t2
        tya
        sec
        sbc t
        bcc @edge
        cmp t2
        bcs setrow
@edge:  lda t2
setrow: sta cy
        lda #0
        sta wrapn
        jmp scr_setpos
v_cud:  stx t
        lda #ROWS-1
        ldy cy
        cpy sbot
        beq @in
        bcs :+
@in:    lda sbot
:       sta t2
        tya
        clc
        adc t
        bcs @edge
        cmp t2
        bcc setrow
@edge:  lda t2
        jmp setrow
v_cuf:  txa
        clc
        adc cx
        bcs @edge
        cmp lastcol
        bcc setcx
@edge:  lda lastcol
setcx:  sta cx
        lda #0
        sta wrapn
        jmp scr_setcol
v_cub:  stx t
        lda cx
        sec
        sbc t
        bcs setcx
        lda #0
        beq setcx
v_cnl:  jsr v_cud
        jmp c_cr
v_cpl:  jsr v_cuu
        jmp c_cr
v_cha:  dex
        txa
        cmp lastcol
        bcc setcx
        lda lastcol
        bne setcx
v_vpa:  dex
        txa
        jmp absrow
v_cup:  dex
        stx t
        ldx par+1
        beq :+
        dex
:       txa
        cmp lastcol
        bcc :+
        lda lastcol
:       sta cx
        lda t
absrow: ldx origin
        beq @abs
        clc
        adc stop
        bcs :+
        cmp sbot
        bcc @set
:       lda sbot
        bcs @set
@abs:   cmp #ROWS
        bcc @set
        lda #ROWS-1
@set:   jmp setrow
homecur:
        lda #0
        sta cx
        jmp absrow
v_cht:  stx cnt
:       jsr c_tab
        dec cnt
        bne :-
        rts
v_cbt:  stx cnt
        ldx cx
@next:  cpx #0
        beq @at
        dex
        beq @at
        lda tabs,x
        beq @next
        dec cnt
        bne @next
@at:    txa
        jmp setcx

v_ed:   lda par
        beq @below
        cmp #1
        beq @above
        cmp #3
        beq @hist
        cmp #2
        bne @no
        ldx #0
        beq @rows
@below: lda cx
        ora cy
        beq @rows0
        jsr @el0
        ldx cy
        inx
@rows:  cpx #ROWS
        bcs @end
        jsr scr_clrrow
        inx
        bne @rows
@rows0: tax
        beq @rows
@el0:   jmp el0
@above: jsr el1
        ldx cy
        beq @end
@up:    dex
        jsr scr_clrrow
        cpx #0
        bne @up
@end:   lda #0
        sta wrapn
        jmp scr_setpos
@hist:  lda #0                  ; xterm's: the scrollback
        sta hcount
        sta hcount+1
@no:    rts

v_el:   lda #0
        sta wrapn
        lda par
        beq el0
        cmp #1
        beq el1
        ldx cy
        jmp scr_clrrow
el0:    lda cx
        bne :+
        ldx cy
        jmp scr_clrrow
:       sta ra
        lda lastcol
        sta rb
        jmp scr_erase
el1:    lda #0
        sta ra
        lda cx
        sta rb
        jmp scr_erase
v_ech:  lda cx
        sta ra
        dex
        txa
        clc
        adc cx
        bcs :+
        cmp lastcol
        bcc :++
:       lda lastcol
:       sta rb
        jmp scr_erase

v_ich:  lda #0
        sta wrapn
        txa
        jmp scr_insch
v_dch:  lda #0
        sta wrapn
        txa
        jmp scr_delch
v_rep:  stx rept
:       lda lastch
        jsr putc
        dec rept
        bne :-
        rts

; Insert and delete lines: the region from the cursor's row, for the time
v_il:   lda #<scr_down
        ldy #>scr_down
        bne ildl
v_dl:   lda #<scr_up
        ldy #>scr_up
ildl:   sta @do+1
        sty @do+2
        lda cy
        cmp stop
        bcc @no
        cmp sbot
        beq :+
        bcs @no
:       lda stop
        pha
        lda alt                 ; (never into the scrollback)
        pha
        lda #1
        sta alt
        lda cy
        sta stop
        stx num
@do:    jsr $FFFF
        dec num
        bne @do
        pla
        sta alt
        pla
        sta stop
        jsr scr_setpos
        jmp c_cr
@no:    rts
v_su:   stx rept
:       jsr scr_up
        dec rept
        bne :-
        jmp scr_setpos
v_sd:   stx rept
:       jsr scr_down
        dec rept
        bne :-
        jmp scr_setpos

v_stbm: dex
        lda par+1
        bne :+
        lda #ROWS
:       cmp #ROWS+1
        bcc :+
        lda #ROWS
:       sec
        sbc #1
        sta t
        cpx t
        bcs @no
        stx stop
        sta sbot
        jmp homecur
@no:    rts

v_tbc:  lda par
        beq @one
        cmp #3
        bne @no
        ldx #79
        lda #0
:       sta tabs,x
        dex
        bpl :-
@no:    rts
@one:   ldx cx
        sta tabs,x
        rts

v_dsr:  lda par
        cmp #5
        bne :+
        ldp sp1, s_ok
        jmp sends
:       cmp #6
        bne @no
        lda #$1B
        jsr send
        lda #'['
        jsr send
        lda cy
        ldx origin
        beq :+
        sec
        sbc stop
:       jsr @num
        lda #';'
        jsr send
        lda cx
        jsr @num
        lda #'R'
        jmp send
@no:    rts
@num:   ldx #'0'
        clc
        adc #1
:       cmp #10
        bcc :+
        sbc #10
        inx
        bne :-
:       pha
        cpx #'0'
        beq :+
        txa
        jsr send
:       pla
        ora #'0'
        jmp send

v_da:   lda par
        bne :+
x_id:   ldp sp1, s_da
        jmp sends
:       rts

v_sm:   lda #1
        bne modes
v_rm:   lda #0
modes:  ldx par
        cpx #4
        bne :+
        sta insmode
:       cpx #20
        bne :+
        sta lnm
:       rts

; DEC's modes, each of the parameters. A: h or l
decmode:
        ldy #1
        cmp #'h'
        beq :+
        dey
:       sty hl
        ldx #0
@next:  stx num
        lda par,x
        ldy hl
        cmp #1
        bne :+
        sty appcur
:       cmp #3                  ; 80 or 132 columns: always 80, but the screen clears
        bne :+
        jsr margins
        jsr clrall
        jmp @done
:       cmp #5
        bne :+
        jsr scnm
        jmp @done
:       cmp #6
        bne :+
        sty origin
        jsr homecur
        jmp @done
:       cmp #7
        bne :+
        sty awrap
:       cmp #25
        bne :+
        sty curvis
:       cmp #47                 ; the alternate screen: 47, 1047 and 1049
        beq @alt
        cmp #255                ; (the others over 254, 2004 say, aren't ours)
        bne @done
        lda parl,x
        cmp #<1047
        beq @alt
        cmp #<1049
        bne @done
@alt:   jsr altscr
@done:  ldx num
        cpx npar
        inx
        bcc @next
        rts

; DECSCNM: every character reversed in its record
scnm:   cpy scrrev
        beq @no
        sty scrrev
        jsr scr_invert
        jsr scr_attr
        jsr scr_setpos
@no:    rts

clrall: ldx #0
:       jsr scr_clrrow
        inx
        cpx #ROWS
        bne :-
        jmp homecur

altscr: cpy alt
        beq @no
        sty alt
        cpy #0
        beq @back
        jsr savecur
        jsr scr_save
        ldx #0
:       jsr scr_clrrow
        inx
        cpx #ROWS
        bne :-
        jmp scr_setpos
@back:  jsr scr_restore
        jmp restcur
@no:    rts

savecur:
        ldx #10
:       lda svl,x
        sta @from+1
        lda svh,x
        sta @from+2
@from:  lda $FFFF
        sta sv,x
        dex
        bpl :-
        rts
restcur:
        ldx #10
:       lda svl,x
        sta @to+1
        lda svh,x
        sta @to+2
        lda sv,x
@to:    sta $FFFF
        dex
        bpl :-
        lda #0
        sta wrapn
        jsr setacs
        jsr scr_attr
        jmp scr_setpos
.define SAVED cx, cy, fg, bg, bold, rev, curul, gl, gset, gset+1, origin
svl:    .lobytes SAVED
svh:    .hibytes SAVED

; ---- Colours ----

v_sgr:  ldx #0
@next:  stx num
        lda par,x
        cmp #30
        bcs @col
        cmp #10
        bcs @off
        tay
        bne :+
        jsr plain
        jmp @done
:       cmp #1
        bne :+
        sta bold
:       cmp #4
        bne :+
        ldy #$FF
        sty curul
:       cmp #5                  ; blinking: bright
        bne :+
        sta bold
:       cmp #7
        bne :+
        sta rev
:       cmp #8
        bne :+
        sta conceal
:       jmp @done
@off:   ldy #0
        cmp #22
        bne :+
        sty bold
:       cmp #24
        bne :+
        sty curul
:       cmp #25
        bne :+
        sty bold
:       cmp #27
        bne :+
        sty rev
:       cmp #28
        bne :+
        sty conceal
:       jmp @done
@col:   cmp #38
        bcs :+
        sbc #29
        sta fg
        jmp @done
:       bne :+
        jsr @ext
        bcs @done
        sta fg
        bcc @done
:       cmp #40
        bcs :+
        lda #7
        sta fg
        bne @done
:       cmp #48
        bcs :+
        sbc #39
        sta bg
        jmp @done
:       bne :+
        jsr @ext
        bcs @done
        sta bg
        bcc @done
:       cmp #49
        bne :+
        lda #0
        sta bg
        beq @done
:       cmp #90
        bcc @done
        cmp #98
        bcs :+
        sbc #81
        sta fg
        bne @done
:       cmp #100
        bcc @done
        cmp #108
        bcs @done
        sbc #91
        sta bg
@done:  ldx num
        cpx npar
        inx
        bcs :+
        jmp @next
:       jmp scr_attr
@ext:   inc num                 ; 5;N or 2;R;G;B: the nearest of 16. Carry: neither
        ldx num
        inx
        cpx #13
        bcs @bad
        lda par-1,x
        cmp #5
        beq @x256
        cmp #2
        bne @bad
        lda par,x               ; R, G, B: which are over half, and is one near full
        ora par+1,x
        ora par+2,x
        cmp #$C0
        lda #0
        bcc :+
        lda #1
:       ldy par+2,x
        jsr @bit
        ldy par+1,x
        jsr @bit
        ldy par,x
        jsr @bit
        inx
        inx
        stx num
@rgb:   clc
        rts
@bit:   cpy #96
        rol
        rts
@bad:   sec
        rts
@x256:  stx num
        lda par,x
        cmp #16
        bcc @rgb
        cmp #232
        bcs @grey
        sbc #15                 ; 36 R + 6 G + B (carry clear: 16)
        ldy #0
:       cmp #36
        bcc :+
        sbc #36
        iny
        bne :-
:       sty ra
        ldy #0
:       cmp #6
        bcc :+
        sbc #6
        iny
        bne :-
:       sta rb
        cmp #5
        beq @brt
        cpy #5
        beq @brt
        ldx ra
        cpx #5
@brt:   lda #0
        rol
        ldx rb
        cpx #2
        rol
        cpy #2
        rol
        ldx ra
        cpx #2
        rol
        clc
        rts
@grey:  ldy #0
        cmp #236
        bcc :+
        ldy #8
        cmp #243
        bcc :+
        ldy #7
        cmp #252
        bcc :+
        ldy #15
:       tya
        clc
        rts

plain:  lda #7
        sta fg
        lda #0
        sta bg
        sta bold
        sta rev
        sta curul
        sta conceal
        rts

; ---- Reset ----

softres:
        jsr margins
        ldx #0
        stx insmode
        stx origin
        stx appcur
        stx lnm
        stx gl
        stx gset
        stx gset+1
        stx acs
        stx wrapn
        inx
        stx curvis
        stx awrap
        jsr plain
        jsr scr_attr
        jmp savecur

reset:  lda #0
        sta scrrev
        sta alt
        sta state
        ldx #79
:       txa
        and #7
        beq :+
        lda #0
        beq :++
:       lda #1
:       sta tabs,x
        dex
        bpl :---
        jsr softres
        jsr clrall
        jmp savecur

        .segment "LOW"          ; at $0400 (main.s moves it there)
; The line drawing set, from $5F
acstab: .byte ' ', $04, $B1, $1A, $1A, $1A, $1A, $F8, $F1, $1A, $1A, $D9, $BF, $DA, $C0, $C5
        .byte $C4, $C4, $C4, $C4, $5F, $C3, $B4, $C1, $C2, $B3, $F3, $F2, $E3, '#', $9C, $FA

seqtab: .word e_esc, g_csi, g_str, g_g0, g_g1, g_hash, g_skip, g_skip
ctrltab:
        .word 0, 0, 0, 0, 0, c_enq, 0, c_bel, c_bs, c_tab, c_lf, c_lf, c_lf, c_cr, c_so, c_si
        .word 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, c_esc, 0, 0, 0, 0

.define ESCS x_csi, x_str, x_str, x_str, x_str, x_g0, x_g1, x_hash, index, x_nel, rindex, x_hts, savecur, restcur, reset, x_id
escch:  .byte "[]P^_()#DEMH78cZ"
NESC    = * - escch
escl:   .lobytes ESCS
esch:   .hibytes ESCS

; (looked up from the end: the most used last)
.define CSIS1 v_cuu, v_cud, v_cub, v_cnl, v_cpl, v_cha, v_cht, v_ed, v_il, v_dl, v_dch, v_su, v_sd, v_ech, v_cbt, v_cha, v_cuf
.define CSIS2 v_rep, v_da, v_vpa, v_cud, v_cup, v_tbc, v_sm, v_rm, v_dsr, v_stbm, savecur, restcur, v_ich, v_cuf, v_el, v_cup, v_sgr
csich:  .byte "ABDEFGIJLMPSTXZ`a"
        .byte "bcdefghlnrsu@CKHm"
NCSI    = * - csich
csil:   .lobytes CSIS1
        .lobytes CSIS2
csih:   .hibytes CSIS1
        .hibytes CSIS2

s_ident: .byte "Chimera-VT", 0
s_da:   .byte $1B, "[?1;2c", 0  ; a VT100 with the advanced video option
s_ok:   .byte $1B, "[0n", 0
        .include "unicode.inc"
