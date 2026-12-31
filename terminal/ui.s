; SPDX-License-Identifier: GPL-3.0-or-later
; ui.s - the status line, the menu and the test page.

        .include "chimera-vt.inc"

        .segment "CODE"

; ---- The status line and the menu ----

; Row X's record blank, its cells A; then OUT writes at column Y of WP
line:   sty t
        pha
        lda slotmap,x
        tay
        lda recl,y
        sta wp
        sta rp
        lda rech,y
        sta wp+1
        sta rp+1
        lda #$80
        sta tags,y
        lda sd018,y
        sta d018t,x
        ldy #79
        lda #' '
:       sta (wp),y
        dey
        bpl :-
        ldy #CELLS+39
        pla
:       sta (wp),y
        dey
        cpy #CELLS
        bcs :-
        ldy t
        rts

; The string at A (low), X (high), to column Y on. Y: the next column
out:    sta @from+1
        stx @from+2
        ldx #0
@from:  lda $FFFF,x
        beq :+
        jsr outch
        inx
        bne @from
:       rts

; A, a character of the status line or the menu: in 40 columns twice, for both halves of its cell
outch:  sta (wp),y
        iny
        pha
        lda wide
        beq :+
        pla
        sta (wp),y
        iny
        rts
:       pla
        rts

; NUM in decimal
outnum: ldx #0
        stx t2
@digit: lda #'0'
        sta t
:       lda num
        cmp tensl,x
        lda num+1
        sbc tensh,x
        bcc :+
        sta num+1
        lda num
        sbc tensl,x
        sta num
        inc t
        bne :-
:       lda t
        cmp #'0'
        bne :+
        cpx #4
        beq :+
        lda t2
        beq :++
        lda t
:       jsr outch
        inc t2
:       inx
        cpx #5
        bne @digit
        rts

.macro  outs str
        lda #<str
        ldx #>str
        jsr out
.endmacro

.macro  at      c80, c40        ; Y: a column of the 80, or half of one of the 40
        ldy #c80
        lda wide
        beq :+
        ldy #c40
:
.endmacro

status: ldx #24
        lda #$30 | 14           ; light blue, reversed
        ldy #2
        jsr line
        outs s_name
        at 14, 24
        lda hview
        ora hview+1
        beq @normal
        outs s_back
        lda hview
        sta num
        lda hview+1
        sta num+1
        jsr outnum
        outs s_of
        lda hcount
        sta num
        lda hcount+1
        sta num+1
        jsr outnum
        lda wide
        bne :+
        outs s_keys
:       jmp @draw
@normal:
        lda online
        bne :+
        outs s_local
        jmp :++
:       ldx baud
        lda baudl,x
        pha
        lda baudh,x
        tax
        pla
        jsr out
        outs s_8n1
:       at 32, 44
        jsr outset
        lda wide
        bne @keys
        ldy #41
        lda hasreu
        bne :+
        outs s_noreu
        jmp :++
:       lda reuk                ; banks * 64
        lsr
        lsr
        sta num+1
        lda reuk
        bne @kb
        lda #64
        sta num+1
        lda #0
        beq @lo
@kb:    lsr
        ror
        ror
        and #$C0
@lo:    sta num
        outs s_reu
        jsr outnum
        lda #'K'
        sta (wp),y
:       ldy #61
        outs s_menu
        jmp @draw
@keys:  ldy #56
        outs s_menu40
@draw:  ldx #24
        jsr rendrow
        jmp scr_setpos          ; (RENDROW moved the driver's pointers to its row)

outset: lda utf8
        beq :+
        outs s_utf8
        rts
:       outs s_cp437
        rts

menu:   lda #1
        jsr boxin
        jmp menudraw
boxin:  sta menuon              ; (1 the menu, more: download.s)
        jsr scr_cursor
        ldx #4                  ; the spare slots in, the rows' own kept there
:       lda slotmap+MENUROW,x
        ldy slotmap+25,x
        sta slotmap+25,x
        tya
        sta slotmap+MENUROW,x
        dex
        bpl :-
        rts
menudraw:
        ldx #MENUROW
@row:   ldy #0
        lda wide
        beq :+
        lda #$30 | 3            ; 40 columns: all 5 rows, cyan, reversed
        jsr line
        jmp @next
:       cpx #MENUROW            ; 80: 3 rows between 2 lines
        beq @rule
        cpx #MENUROW+4
        beq @rule
        lda #7
        jsr line
        jmp @next
@rule:  lda #3
        jsr line
        ldy #79
        lda #$CD
:       sta (wp),y
        dey
        bpl :-
@next:  inx
        cpx #MENUROW+5
        bne @row
        ldx #0
        lda wide
        beq @item
        ldx #N80
@item:  stx num
        ldy mrow,x
        lda slotmap,y
        tay
        lda recl,y
        sta wp
        lda rech,y
        sta wp+1
        ldy mcol,x
        lda mstrl,x
        pha
        lda mstrh,x
        tax
        pla
        jsr out
        ldx num
        lda mval,x
        beq @none
        jsr value
@none:  ldx num
        inx
        cpx #N80
        beq @drawn
        cpx #N80+N40
        bne @item
@drawn: ldx #MENUROW
:       jsr rowrec
        jsr rendrow
        inx
        cpx #MENUROW+5
        bne :-
        rts

; What a setting is now, by its letter
value:  cmp #'B'
        bne :+
        ldx baud
        lda baudl,x
        pha
        lda baudh,x
        jmp @out
:       cmp #'C'
        bne :+
        jmp outset
:       cmp #'D'
        bne :+
        lda delbs
        asl
        ora wide
        tax
        bpl @tab
:       cmp #'E'
        bne :+
        lda echo
        ora #4
        tax
        bne @tab
:       cmp #'F'
        bne :+
        lda flow
        ora #6
        tax
        bne @tab
:       lda wide
        ora #8
        tax
@tab:   lda vall,x
        pha
        lda valh,x
@out:   tax
        pla
        jmp out

menukey:
        ldx menuon
        dex
        beq :+
        jmp dlkey
:       cmp #'g'
        bne :+
        jmp dlopen
:       cmp #'b'
        bne :+
        ldx baud
        inx
        txa
        and #3
        sta baud
        jsr setbaud
        jmp @again
:       cmp #'c'
        bne :+
        lda utf8
        eor #1
        sta utf8
        lda #0
        sta state
        jmp @again
:       cmp #'d'
        bne :+
        lda delbs
        eor #1
        sta delbs
        jmp @again
:       cmp #'e'
        bne :+
        lda echo
        eor #1
        sta echo
        jmp @again
:       cmp #'f'
        bne :+
        lda flow
        eor #1
        sta flow                ; first: from here on the interrupt asks the new way, and this ends a pause of the old
        jsr release
@again: jsr menudraw
        jmp status
:       cmp #'q'
        bne :+
        jsr release             ; don't leave the modem waiting
        lda frame
        clc
        adc #10
        sta t
@wait:  jsr txpump
        lda xchar
        beq @quit
        lda frame
        cmp t
        bne @wait
@quit:  sei
        lda #0
        sta $D01A
        lda board
        beq @reset
        jsr vquit               ; (back to the program, if ESC T started this)
@reset: lda #$37
        sta $01
        jmp ($FFFC)
:       cmp #'x'
        bne :+
        jsr boxout
        jmp width
:       cmp #'t'                ; (made for 80 columns)
        bne :+
        lda wide
        beq @demo
        rts
:
        cmp #13
        beq boxout
        cmp #K_MENU
        beq boxout
        cmp #$1B
        beq boxout
        rts
@demo:  jsr boxout
        ldp sp1, demo
        jmp emits
boxout: ldx #4
:       lda slotmap+MENUROW,x
        ldy slotmap+25,x
        sta slotmap+25,x
        tya
        sta slotmap+MENUROW,x
        lda #$80
        sta dtag+MENUROW,x
        dex
        bpl :-
        lda #0
        sta menuon
        lda #MENUROW
        sta rowt
        lda #MENUROW+4
        sta rowb
        jsr refresh
        jmp scr_setpos

        .segment "DLDATA"               ; (there is no room in the other)
s_bs:   .byte "backspace (08)", 0
s_del:  .byte "delete (7F)", 0
s_bs4:  .byte "BS", 0
s_del4: .byte "DEL", 0
s_rts:  .byte "RTS", 0
s_xon:  .byte "XON/XOFF", 0
s_on:   .byte "on", 0
s_off:  .byte "off", 0
s_80:   .byte "80", 0
s_40:   .byte "40", 0
m_get:  .byte "G  Get a web file", 0
m_get4: .byte "G  Get file", 0

        .segment "RODATA"
tensl:  .byte <10000, <1000, 100, 10, 1
tensh:  .byte >10000, >1000, 0, 0, 0

s_name: .byte "Chimera-VT", 0
s_local: .byte "No modem: local", 0
s_8n1:  .byte " 8N1", 0
s_utf8: .byte "UTF-8", 0
s_cp437: .byte "CP437", 0
s_noreu: .byte "No REU", 0
s_reu:  .byte "REU ", 0
s_menu: .byte "C= F5 menu  VT100", 0
s_back: .byte "SCROLLBACK  ", 0
s_of:   .byte " of ", 0
s_keys: .byte " lines    C= F1 back  C= F3 forward", 0
s_setup: .byte " Chimera-VT settings ", 0
s_menu40: .byte "C= F5 menu", 0
m_baud: .byte "B  Baud rate ", 0
m_set:  .byte "C  Characters ", 0
m_del:  .byte "D  DEL sends ", 0
m_echo: .byte "E  Local echo ", 0
m_flow: .byte "F  Flow control ", 0
m_flow4: .byte "F  Flow ", 0
m_width: .byte "X  Columns ", 0
m_demo: .byte "T  Test page", 0
m_reset: .byte "Q  Quit: reset the C64", 0
m_quit: .byte "Q  Quit", 0
m_exit: .byte "RETURN  back to the terminal", 0
.define VALS s_del, s_del4, s_bs, s_bs4, s_off, s_on, s_rts, s_xon, s_80, s_40
vall:   .lobytes VALS
valh:   .hibytes VALS

; The menu's texts: for 80 columns, then for 40. Row, column (in halves of a cell), the setting that follows
N80     = 11
N40     = 9
.define MSTRS s_setup, m_baud, m_set, m_del, m_echo, m_demo, m_reset, m_flow, m_width, m_get, m_exit
.define MSTRS4 m_baud, m_set, m_del, m_echo, m_flow4, m_width, m_quit, m_get4, m_exit
mstrl:  .lobytes MSTRS
        .lobytes MSTRS4
mstrh:  .hibytes MSTRS
        .hibytes MSTRS4
mrow:   .byte MENUROW, MENUROW+1, MENUROW+1, MENUROW+1, MENUROW+2, MENUROW+2, MENUROW+2, MENUROW+3, MENUROW+3, MENUROW+3, MENUROW+4
        .byte MENUROW, MENUROW, MENUROW+1, MENUROW+1, MENUROW+2, MENUROW+2, MENUROW+3, MENUROW+3, MENUROW+4
mcol:   .byte 29, 3, 29, 56, 3, 29, 56, 3, 29, 56, 26
        .byte 2, 42, 2, 42, 2, 42, 2, 42, 2
mval:   .byte 0, "BCDE", 0, 0, "FX", 0, 0
        .byte "BCDEFX", 0, 0, 0

; The menu's test page: in CP437's line drawing by way of ESC ( 0, so it is the same with UTF-8
demo:   .byte $1B, "[0m", $1B, "[2J", $1B, "[H", $1B, "(0", $1B, "[36ml"
        .byte "q", $1B, "[77b", "k", 13, 10
        .byte "x", $1B, "[78C", "x", 13, 10
        .byte "m", "q", $1B, "[77b", "j", $1B, "(B"
        .byte $1B, "[2;4H", $1B, "[1;37mChimera-VT", $1B, "[0m  80 columns, 24 rows, 16 colours", $1B, "[2;60H", $1B, "[33mVT100 / X3.64", $1B, "[0m"
        .byte $1B, "[5;1HColours  "
        .byte $1B, "[31mred ", $1B, "[32mgreen ", $1B, "[33mbrown ", $1B, "[34mblue ", $1B, "[35mmagenta ", $1B, "[36mcyan ", $1B, "[37mgrey"
        .byte $1B, "[6;10H", $1B, "[1;31mred ", $1B, "[32mgreen ", $1B, "[33myellow ", $1B, "[34mblue ", $1B, "[35mmagenta ", $1B, "[36mcyan ", $1B, "[37mwhite", $1B, "[0m"
        .byte $1B, "[7;10H", $1B, "[41m      ", $1B, "[42m      ", $1B, "[43m      ", $1B, "[44m      ", $1B, "[45m      ", $1B, "[46m      ", $1B, "[47m      ", $1B, "[0m"
        .byte $1B, "[9;1HStyles   plain  ", $1B, "[1mbold", $1B, "[0m  ", $1B, "[4munderlined", $1B, "[0m  ", $1B, "[7m reversed ", $1B, "[0m  ", $1B, "[4;7m both ", $1B, "[0m"
        .byte $1B, "[11;1HText     ABCDEFGHIJKLMNOPQRSTUVWXYZ abcdefghijklmnopqrstuvwxyz"
        .byte $1B, "[12;10H0123456789 !", $22, "#$%&'()*+,-./:;<=>?@[", $5C, "]^_`{|}~"
        .byte $1B, "[13;10HThe quick brown fox jumps over the lazy dog."
        .byte $1B, "[15;1HLines    ", $1B, "(0lqqqwqqqk  aaaa", $1B, "[16;10Hx   x   x  `fgh~", $1B, "[17;10Htqqqnqqqu", $1B, "[18;10Hmqqqvqqqj", $1B, "(B"
        .byte $1B, "[20;1H", 0
