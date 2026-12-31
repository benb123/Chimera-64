; SPDX-License-Identifier: GPL-3.0-or-later
; keyboard.s - the keyboard, and what the keys send.

        .include "chimera-vt.inc"

        .segment "CODE"

; ---- The keyboard ----

; A key just pressed, or repeating: its code in A, or 0
keys:   lda #0
        sta mods
        ldx #7
@scan:  lda colsel,x
        sta $DC00
:       lda $DC01
        cmp $DC01
        bne :-
        eor #$FF
        sta matrix,x
        dex
        bpl @scan
        lda #$FF
        sta $DC00
        lda matrix+1            ; the modifiers, out of the way
        and #$80
        beq :+
        inc mods
:       lda matrix+6
        and #$10
        beq :+
        lda #1
        ora mods
        sta mods
:       lda matrix+7
        and #$20
        beq :+
        lda #2
        ora mods
        sta mods
:       lda matrix+7
        and #$04
        beq :+
        lda #4
        ora mods
        sta mods
:       lda matrix+1
        and #$7F
        sta matrix+1
        lda matrix+6
        and #$EF
        sta matrix+6
        lda matrix+7
        and #$DB
        sta matrix+7
        ldx #7                  ; one that wasn't down before
@new:   lda prevm,x
        eor #$FF
        and matrix,x
        bne @found
        dex
        bpl @new
        jsr @keep
        lda curkey              ; or the last one still down
        beq @none
        and #7
        tay
        lda bits,y
        sta t
        lda curkey
        lsr
        lsr
        lsr
        and #7
        tax
        lda matrix,x
        and t
        beq @up
        dec keycnt
        bne @none
        lda #3
        sta keycnt
        bne @code
@up:    lda #0
        sta curkey
@none:  lda #0
        rts
@keep:  ldy #7
:       lda matrix,y
        sta prevm,y
        dey
        bpl :-
        rts
@found: ldy #$FF
:       iny
        lsr
        bcc :-
        sty t
        txa
        asl
        asl
        asl
        ora t
        ora #$80                ; (0 is none)
        sta curkey
        jsr @keep
        lda #20
        sta keycnt
@code:  lda curkey
        and #$3F
        tax
        lda mods
        and #2
        bne @cbm
        lda mods
        lsr
        bcs @shift
        lda keyplain,x
        jmp @ctrl
@shift: lda keyshift,x
        jmp @ctrl
@cbm:   lda keycbm,x
@ctrl:  tay
        lda mods
        and #4
        beq @same
        tya
        bmi @same
        cmp #' '
        beq @nul
        cmp #'2'
        beq @nul
        cmp #$1B
        beq @escw
        cmp #$40
        bcc @same
        and #$1F
        rts
@nul:   lda #0                  ; ^@: to the modem from here
        jsr send
        lda #0
        rts
@escw:  lda #K_ESCW
        rts
@same:  tya
        rts

; A key: 0 to $7F to send, more: see the K_s
dokey:  ldx menuon
        beq :+
        jmp menukey
:       ldx escw                ; CTRL + <- then X: 40 columns or 80; T: back to the program ESC T left. Anything else: they are sent
        beq @plain
        ldx #0
        stx escw
        sta t
        and #$5F
        cmp #'X'
        beq wkey
        cmp #'T'
        beq skey
        lda t
        pha
        lda #$1B
        jsr @plain
        pla
@plain: cmp #K_ESCW
        bne :+
        inc escw
norepeat:
        lda #0                  ; held down: once is enough
        sta curkey
        rts
skey:   jmp vaway
wkey:   jsr norepeat
        lda hview
        ora hview+1
        beq width
        jsr histend
width:  jsr scr_width
        jmp status
:       cmp #K_HUP
        bne :+
        jmp histup
:       cmp #K_HDN
        bne :+
        ldx hview
        bne @dn
        ldx hview+1
        bne @dn
        rts
@dn:    jmp histdn
:       pha
        lda hview               ; any other key: back to the screen
        ora hview+1
        beq :+
        jsr histend
:       pla
        cmp #K_MENU
        bne :+
        jmp menu
:       cmp #K_CLEAR
        bne :+
        jmp clrall
:       cmp #$80
        bcs @seq
        cmp #$7F
        bne @one
        ldx delbs
        beq @one
        lda #8
@one:   ldx online
        beq @loop
        ldx echo
        beq @send
        pha
        jsr @loop
        pla
@send:  jmp send
@loop:  cmp #$7F                ; on the screen itself: no modem, or local echo
        beq @rub
        cmp #8
        beq @rub
        cmp #13
        bne :+
        jsr emit
        lda #10
:       jmp emit
@rub:   ldp sp1, s_rub
        jmp emits
@seq:   and #$1F
        tax
        lda keysl,x
        sta sp1
        lda keysh,x
        sta sp1+1
        ldy online
        beq @local
        lda #$1B
        jsr send
        ldy #0
        lda (sp1),y
        cmp #'['
        bne @rest
        lda appcur              ; the cursor keys have two forms
        beq @br
        iny
        iny
        lda (sp1),y
        bne @br                 ; (longer than [A: not a cursor key)
        dey
        lda (sp1),y
        cmp #'Z'
        beq @br
        lda #'O'
        jsr send
        inc sp1
        bne @rest
        inc sp1+1
@rest:  jmp sends
@br:    jmp sends
@local: lda #$1B
        jsr emit
        jmp emits

        .segment "RODATA"
s_rub:  .byte 8, " ", 8, 0

; The keyboard, by CIA 1's port A line and B bit. DEL is $7F (or $08: the menu), <- is ESC, RUN/STOP is TAB
        .macro keymap k0,k1,k2,k3,k4,k5,k6,k7
        .byte k0,k1,k2,k3,k4,k5,k6,k7
        .endmacro
keyplain:
        keymap $7F, 13, K_RIGHT, K_F1+6, K_F1, K_F1+2, K_F1+4, K_DOWN
        .byte "3wa4zse", 0
        .byte "5rd6cftx"
        .byte "7yg8bhuv"
        .byte "9ij0mkon"
        .byte "+pl-.:@,"
        .byte $5C, "*;", K_HOME, 0, "=^/"
        .byte "1", $1B, 0, "2 ", 0, "q", 9
keyshift:
        keymap K_DELF, 13, K_LEFT, K_F1+7, K_F1+1, K_F1+3, K_F1+5, K_UP
        .byte "#WA$ZSE", 0
        .byte "%RD&CFTX"
        .byte "'YG(BHUV"
        .byte ")IJ0MKON"
        .byte "+PL_>[`<"
        .byte "|*]", K_END, 0, "=~?"
        .byte "!", $1B, 0, $22, " ", 0, "Q", K_BTAB
keycbm:
        keymap $7F, 13, K_PGUP, K_CLEAR, K_HUP, K_HDN, K_MENU, K_PGDN
        .byte "3wa4zse", 0
        .byte "5rd6cftx"
        .byte "7yg8bhuv"
        .byte "9ij0mkon"
        .byte "+pl_.{`,"
        .byte "|*}", K_HOME, 0, "=~/"
        .byte "1", $1B, 0, "2 ", 0, "q", 9

.define KEYS q_up, q_dn, q_rt, q_lf, q_ho, q_en, q_f1, q_f2, q_f3, q_f4, q_f5, q_f6, q_f7, q_f8, q_bt, q_de, q_pu, q_pd
keysl:  .lobytes KEYS
keysh:  .hibytes KEYS
q_up:   .byte "[A", 0
q_dn:   .byte "[B", 0
q_rt:   .byte "[C", 0
q_lf:   .byte "[D", 0
q_ho:   .byte "[H", 0
q_en:   .byte "[F", 0
q_f1:   .byte "OP", 0
q_f2:   .byte "OQ", 0
q_f3:   .byte "OR", 0
q_f4:   .byte "OS", 0
q_f5:   .byte "[15~", 0
q_f6:   .byte "[17~", 0
q_f7:   .byte "[18~", 0
q_f8:   .byte "[19~", 0
q_bt:   .byte "[Z", 0
q_de:   .byte "[3~", 0
q_pu:   .byte "[5~", 0
q_pd:   .byte "[6~", 0

bits:   .byte 1, 2, 4, 8, 16, 32, 64, 128
colsel: .byte $FE, $FD, $FB, $F7, $EF, $DF, $BF, $7F
