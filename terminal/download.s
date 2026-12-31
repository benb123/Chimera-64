; SPDX-License-Identifier: GPL-3.0-or-later
; download.s - a file from the web to disk: ESP-HushWiFi's AT$GET fetches it, the KERNAL writes it.
;
; The KERNAL's bus routines switch interrupts off for far longer than the ACIA can wait. So it goes in turns: 3KB come in,
; irq.s asks for a pause (XOFF), and once nothing more has come for a while the buffer goes to the drive with every
; interrupt off. Then XON.
; 80 columns on a standard C64 need the raster interrupt in every row, so meanwhile there is a plain screen of the
; VIC's own text: matrix PLAIN with the character ROM, in VIC bank 2. The Chimera-64's 80 columns just stay.
;
; It all runs at $C000, where the scrollback without a REU would end (main.s copies it there).

        .include "chimera-vt.inc"

PLAIN   = $A000                 ; the scrollback's: kept at PKEEP meanwhile
PKEEP   = $FC00                 ; 1000 bytes (TXTMP and CONVED are in there: nothing uses them while the plain screen shows)
TAILNC  = 14                    ; the longest that can follow the contents: CR LF NO CARRIER CR LF

.macro  puts    str
        lda #<str
        ldx #>str
        jsr dputs
.endmacro
.macro  sendz   str
        ldp sp1, str
        jsr sends
.endmacro

        .segment "DLBSS"
lb:     .res 80                 ; the line being made up
lpos:   .res 1
url:    .res 201
name:   .res 17
drive:  .res 3
flen:   .res 3                  ; the fields' lengths
named:  .res 1                  ; the name was typed, not made from the address (DLINIT: after FLEN)
fld:    .res 1                  ; the field being typed in; 3: waiting for a key at the end
lbuf:   .res 40                 ; a line from the modem
llen:   .res 1
reason: .res 39                 ; why not
echoing: .res 1                 ; what comes in goes to the terminal's screen too
sawok:  .res 1
stopped: .res 1
tmr:    .res 2                  ; frames since it was set to 0
quiet:  .res 2                  ; frames since something came in
seen:   .res 2                  ; IRXW as it was then
oldflow: .res 1
sized:  .res 1                  ; the size is known: LEFT is what's still to come
left:   .res 3
got:    .res 3                  ; bytes on the disk
n24:    .res 3
av:     .res 2                  ; how much is in the buffer
fn:     .res 2                  ; how much of it to write
why:    .res 39                 ; REASON, while that is needed for something else
isopen: .res 1
mine:   .res 1                  ; the file on the disk is ours: part of it goes again
pshows: .res 1                  ; the plain screen shows
svd018: .res 40
sv318:  .res 2
sv2a1:  .res 1
dev:    .res 1

        .segment "INIT"
dlinit: lda #0
        ldx #3
:       sta flen,x
        dex
        bpl :-
        rts

        .segment "DLCODE"

; ---- Text: DLINE begins a line, DPUTS and DPUTC add to it, DSHOW A puts it on line A (0-4) of the box ----

dline:  lda #0
        sta lpos
        rts
dputs:  sta wp
        stx wp+1
        ldy #0
:       lda (wp),y
        beq :+
        jsr dputc
        iny
        bne :-
:       rts
dputc:  ldx lpos
        cpx #76
        bcs :+
        sta lb,x
        inc lpos
:       rts

dshow:  ldx lpos                ; (ends in a 0)
        pha
        lda #0
        sta lb,x
        pla
        ldx pshows
        beq @box
        asl                     ; every other row from 8 on: 40 * (8 + 2 * A)
        tax
        lda prowl,x
        sta wp
        lda prowl+1,x
        sta wp+1
        ldy #37
        lda #' '
:       sta (wp),y
        dey
        bpl :-
        iny
@pchar: lda lb,y
        beq @pend
        cmp #$40                ; ASCII to the ROM's lower case set
        bcc @pput
        cmp #$60
        bcc :+
        and #$1F
        bpl @pput
:       cmp #'['
        bcs :+
        ora #$40
        bne @pput
:       cmp #'_'
        bne :+
        lda #$64
        bne @pput
:       and #$1F
@pput:  sta (wp),y
        iny
        cpy #38
        bne @pchar
@pend:  rts
@box:   clc
        adc #MENUROW
        tax
        ldy wide
        beq :+
        lda #$30 | 3
        jsr line
        ldy #2
        bne @text
:       lda #7
        cpx #MENUROW
        beq :+
        cpx #MENUROW+4
        bne :+++
:       lda #3
        jsr line                ; 80 columns: lines above and below, as the menu
        ldy #79
        lda #$CD
:       sta (wp),y
        dey
        bpl :-
        ldy #3
        bne @text
:       ldy #0
        jsr line
        ldy #3
@text:  stx rb
        lda #<lb
        ldx #>lb
        jsr out
        ldx rb
        jsr rowrec
        jmp rendrow

; The text TEXTS+X on line A
drow:   pha
        stx rc
        jsr dline
        lda rc
        clc
        adc #<texts
        ldx #>texts
        bcc :+
        inx
:       jsr dputs
        pla
        jmp dshow

; Line A of the box empty
dclear: pha
        jsr dline
        pla
        jmp dshow

; ---- The box, and typing into it ----

; From the menu
dlopen: jsr boxout              ; what has come in first
        jsr drain
        lda #2
        jsr boxin
        lda #0
        sta fld
        sta pshows
        lda flen+2
        bne ddraw
        lda #'8'
        sta drive
        inc flen+2
ddraw:  jsr dline
        puts t_title
        lda #0
        jsr dshow
        ldx #0
@field: stx ra
        jsr dline
        ldx ra
        lda labl,x
        pha
        lda labh,x
        tax
        pla
        jsr dputs
        ldx ra
        lda fbufl,x
        sta wp
        lda fbufh,x
        sta wp+1
        lda flen,x              ; its end, if it is too long
        ldy wide
        sec
        sbc fshow,y
        bcs :+
        lda #0
:       tay
@char:  tya
        ldx ra
        cmp flen,x
        beq :+
        lda (wp),y
        jsr dputc
        iny
        bne @char
:       cpx fld
        bne :+
        lda #'_'
        jsr dputc
:       lda ra
        clc
        adc #1
        pha
        jsr dshow
        pla
        tax
        cpx #3
        bne @field
        ldx #t_hint-texts
        lda #4
        jmp drow

; A key while it is open (menukey's)
dclose: jmp boxout
dlkey:  ldx fld
        cpx #3
        beq dclose
        cmp #$1B
        beq dclose
        cmp #K_MENU
        beq dclose
        cmp #13
        beq @next
        cmp #K_CLEAR            ; (CLR, HOME)
        beq @empty
        cmp #K_HOME
        beq @empty
        ldy fbufl,x
        sty wp
        ldy fbufh,x
        sty wp+1
        ldy flen,x
        cmp #$7F
        beq @del
        cmp #' '
        bcc @no
        cmp #$7F
        bcs @no
        sta t
        cpx #1
        bne :++
        ldx #nbad-1             ; (but a comma and a type may be typed)
:       cmp bad-1,x
        beq @no
        dex
        bne :-
        ldx #1
:       tya
        cmp fmax,x
        bcs @no
        lda t
        sta (wp),y
        inc flen,x
@typed: cpx #1
        bne :+
        stx named
:       jmp ddraw
@del:   tya
        beq @no
        dec flen,x
        jmp @typed
@empty: lda #0
        sta flen,x
        jmp @typed
@no:    rts
@next:  lda flen,x
        beq @no
        cpx #2
        beq @go
        inx
        stx fld
        cpx #1
        bne :+
        jsr mkname
:       jmp ddraw
@go:    ldx #0                  ; the drive's number: 8 to 30
        stx dev
:       lda drive,x
        sec
        sbc #'0'
        cmp #10
        bcs @no
        ldy dev
        beq :++
        clc
:       adc #10
        dey
        bne :-
:       sta dev
        inx
        cpx flen+2
        bne :---
        cmp #8
        bcc @no
        cmp #31
        bcs @no
        jmp dlrun

; The file's name from the address: what is after the last /, up to 16 characters
mkname: lda named
        beq :+
        lda flen+1
        bne @done
:       ldy #0
        sty named
@part:  ldx #0                  ; a part begins
@char:  cpy flen
        beq @end
        lda url,y
        iny
        cmp #'/'
        beq @part
        cmp #'?'
        beq @end
        cmp #'#'
        beq @end
        stx t
        ldx #nbad-1             ; what the drive gives a meaning to
:       cmp bad,x
        beq @skip
        dex
        bpl :-
        ldx t
        cpx #16
        bcs @char
        sta name,x
        inx
        bne @char
@skip:  ldx t
        jmp @char
@end:   txa
        bne :+
        ldx #indexl-1
@index: lda s_index,x
        sta name,x
        dex
        bpl @index
        ldx #indexl
:       stx flen+1
@done:  rts

; ---- The modem ----

; A byte that has come in: carry set if there is none
getb:   lda irxw+1
        cmp rxr
        bne :+
        lda irxw+2
        cmp rxr+1
        beq @none
:       ldy #0
        lda (rxr),y
        inc rxr
        bne :+
        inc rxr+1
        ldy rxr+1
        cpy #>(RXBUF+$1000)
        bcc :+
        ldy #>RXBUF
        sty rxr+1
:       clc
@none:  rts

; All there is, to the terminal's screen
drain:  jsr getb
        bcs :+
        jsr emit
        jmp drain
:       rts

; To be called all the time: sends, counts frames, looks at the keys
idle:   jsr txpump
        lda frame
        cmp lastfr
        beq @done
        sta lastfr
        inc tmr
        bne :+
        inc tmr+1
:       lda irxw+1
        cmp seen
        bne @came
        lda irxw+2
        cmp seen+1
        bne @came
        inc quiet
        bne @keys
        inc quiet+1
        bne @keys
@came:  lda irxw+1
        sta seen
        lda irxw+2
        sta seen+1
        lda #0
        sta quiet
        sta quiet+1
@keys:  jsr keys
        cmp #$1B
        beq :+
        cmp #9                  ; RUN/STOP
        bne @done
:       sta stopped
@done:  rts

; A line from the modem in LBUF, ended by a 0: carry clear when it is complete. X its length
rxline: jsr getb
        bcs @none
        ldx echoing
        beq :+
        pha
        jsr emit
        pla
:       cmp #13
        beq @line
        cmp #' '
        bcc rxline
        ldx llen
        cpx #39
        bcs rxline
        sta lbuf,x
        inc llen
        bne rxline
@line:  ldx llen
        lda #0
        sta lbuf,x
        sta llen
        clc
        rts
@none:  jsr release             ; (nothing is left here: if it was asked to stop, it may go on)
        sec
        rts

; What it means: A 1 OK, 2 no, 3 CONNECT, 0 nothing yet (kept in REASON if it says something)
class:  lda lbuf
        beq @zero
        cmp #'A'                ; the command itself, shown
        beq @zero
        cmp #'O'
        bne :+
        lda lbuf+1
        cmp #'K'
        bne @text
        lda #1
        rts
:       cmp #'C'
        bne :+
        lda lbuf+4
        cmp #'E'
        bne @text
        lda #3
        rts
:       cmp #'E'
        bne :+
        lda lbuf+1
        cmp #'R'
        bne @text
        lda #2
        rts
:       cmp #'N'                ; NO ANSWER, not: Not connected
        bne @text
        lda lbuf+1
        cmp #'O'
        bne @text
        lda reason
        bne :+
        jsr @text
:       lda #2
        rts
@text:  ldx #0
:       lda lbuf,x
        sta reason,x
        beq @zero
        inx
        cpx #38
        bne :-
        lda #0
        sta reason,x
@zero:  lda #0
        rts

; Its answer, in at most A * 256 frames: as CLASS, 0 none came
answer: sta cnt
        jsr zero
@loop:  jsr idle
        lda stopped
        bne @none
:       jsr rxline
        bcs :+
        jsr class
        cmp #0
        beq :-
        rts
:       lda tmr+1
        cmp cnt
        bcc @loop
@none:  lda #0
        rts

zero:   lda #0
        sta tmr
        sta tmr+1
        rts

; A frames, reading lines: SAWOK
wait:   sta cnt
        jsr zero
        sta sawok
@loop:  jsr idle
:       jsr rxline
        bcs :+
        jsr class
        cmp #1
        bne :-
        sta sawok
        beq :-
        bne :-
:       lda tmr
        cmp cnt
        bcc @loop
        rts

; What waits in the buffer: AV
avail:  lda irxw+2              ; (again if the interrupt turned the page between the two)
        ldx irxw+1
        cmp irxw+2
        bne avail
        tay
        txa
        sec
        sbc rxr
        sta av
        tya
        sbc rxr+1
        and #$0F
        sta av+1
        rts

; The modem stops, and what was on its way has come. Carry set: it does not stop
pause:  lda xoff
        bne :+
        lda #XOFF
        sta xoff
        sta xchar
:       jsr zero
        sta quiet
        sta quiet+1
@loop:  jsr idle
        jsr avail
        cmp #$0F
        bcs @done
        lda xchar
        bne @loop
        lda quiet
        cmp #9                  ; (the way there and back can have buffers of its own)
        bcs @quiet
        lda tmr+1
        beq @loop
        sec
        rts
@quiet: clc
@done:  rts

; ---- The drive ----

; The KERNAL in, no interrupts (it ends its SEI with CLI)
kon:    sei
        lda #0
        sta $D01A
        lda #$7F
        sta $DC0D
        lda $DC0D
        lda $0318               ; its NMI's vector, and whether RS-232 is busy: both ours otherwise
        sta sv318
        lda $0319
        sta sv318+1
        lda $02A1
        sta sv2a1
        lda #<nmi
        sta $0318
        lda #>nmi
        sta $0319
        lda #0
        sta $02A1
        sta $90
        sta $94
        lda #$7F
        sta $DC00
        lda #$36
        sta $01
        rts
koff:   sei
        lda #$35
        sta $01
        lda sv318
        sta $0318
        lda sv318+1
        sta $0319
        lda sv2a1
        sta $02A1
        lda $DC0D
        bit how
        bmi @cia
        lda #1                  ; the raster interrupt goes on where it was: its next line is still in the VIC
        sta $D019
        sta $D01A
        lda ri                  ; which is up to a frame away: nothing may come in before
        cli
:       cmp ri
        beq :-
        rts
@cia:   lda #$81
        sta $DC0D
        cli
        rts

; The drive listens on channel A. Minus: there is none
klisten: pha
        lda dev
        jsr $FFB1               ; LISTEN
        pla
        jsr $FF93               ; SECOND
        lda $90
        rts

; How it is: its message in REASON, carry set if that is an error
kstat:  lda #0
        sta reason
        sta $90
        lda dev
        jsr $FFB4               ; TALK
        ldx #0
        lda $90
        bmi @end
        lda #$6F
        jsr $FF96               ; TKSA
        ldx #0
@char:  stx t2
        jsr $FFA5               ; ACPTR
        ldx t2
        cmp #13
        beq @end
        and #$7F
        cpx #38                 ; (all of it, or the rest would be the next answer)
        bcs :+
        sta reason,x
        inx
:       lda $90
        beq @char
@end:   lda #0
        sta reason,x
        txa
        pha
        jsr $FFAB               ; UNTLK
        pla
        beq knone
        lda reason
        cmp #'2'
        rts
knone:  ldx #0
:       lda t_nodrv,x
        sta reason,x
        beq :+
        inx
        bne :-
:       sec
        rts

; The file's name to the drive, up to a comma; X where that is
kname:  ldx #0
:       cpx flen+1
        beq :+
        lda name,x
        cmp #','
        beq :+
        jsr kchar
        bne :-
:       rts
; A letter as PETSCII
kchar:  stx t2
        cmp #'a'
        bcc :+
        and #$5F
:       jsr $FFA8               ; CIOUT
        ldx t2
        inx
        rts

; A new file. Carry set: no, see REASON
kopen:  jsr kon
        lda #$F1
        jsr klisten
        bmi @none
        jsr kname
        ldy #0
        cpx flen+1
        beq @type
        ldy #2                  ; ,P unless the name says
:       lda name,x
        jsr kchar
        cpx flen+1
        bne :-
@type:  lda s_pw,y
        beq @named
        jsr $FFA8
        iny
        bne @type
@named: jsr $FFAE               ; UNLSN
        lda $90                 ; (another drive answers ATN as well: only now is it certain that ours is there.
        bmi @none               ; TKSA would wait for it for ever)
        jsr kstat
@out:   php
        jsr koff
        plp
        bcs :+
        inc isopen
        inc mine
:       rts
@none:  jsr $FFAE
        jsr knone
        bcs @out

; FN bytes from the buffer to the file. Carry set: it failed, see REASON
kwrite: jsr kon
        lda #$61
        jsr klisten
        bmi @bad
@byte:  lda fn
        ora fn+1
        beq @end
        lda fn
        bne :+
        dec fn+1
:       dec fn
        lda #$35                ; (the buffer is under the ROM)
        sta $01
        ldy #0
        lda (rxr),y
        ldy #$36
        sty $01
        inc rxr
        bne :+
        inc rxr+1
        ldy rxr+1
        cpy #>(RXBUF+$1000)
        bcc :+
        ldy #>RXBUF
        sty rxr+1
:       jsr $FFA8
        lda $90
        bne @bad
        bit $DC01               ; (KON has set the row for RUN/STOP)
        bmi :+
        lda #1
        sta stopped
:       inc got
        bne @byte
        inc got+1
        bne @byte
        inc got+2
        jmp @byte
@bad:   jsr $FFAE
        jsr kstat
        sec
        bcs @out
@end:   jsr $FFAE
        jsr kstat
@out:   php
        jsr koff
        plp
        rts

; The file closed. Carry set: that failed
kclose: lda isopen
        beq @no
        jsr kon
        lda #$E1
        jsr klisten
        jsr $FFAE
        jsr kstat
        php
        jsr koff
        plp
        dec isopen
        rts
@no:    clc
        rts

; And deleted: part of a file is no use
kscratch:
        jsr kon
        lda #$6F
        jsr klisten
        lda #'S'
        jsr $FFA8
        lda #':'
        jsr $FFA8
        jsr kname
        jsr $FFAE
        jsr kstat
        jmp koff

; ---- The plain screen ----

plainon:
        lda how
        bmi @no
        ldx #0                  ; what is there, kept; and it blank
:       lda PLAIN,x
        sta PKEEP,x
        lda PLAIN+$100,x
        sta PKEEP+$100,x
        lda PLAIN+$200,x
        sta PKEEP+$200,x
        lda #' '
        sta PLAIN,x
        sta PLAIN+$100,x
        sta PLAIN+$200,x
        inx
        bne :-
:       lda PLAIN+$300,x
        sta PKEEP+$300,x
        lda #' '
        sta PLAIN+$300,x
        inx
        cpx #<1000
        bne :-
        lda #15
        ldx #0
:       sta $D800,x
        sta $D900,x
        sta $DA00,x
        sta $DB00,x
        inx
        bne :-
        ldx #39                 ; every row the same matrix and set: it stands without the interrupt
:       lda d018t,x
        sta svd018,x
        lda #$86
        sta d018t,x
        dex
        bpl :-
        lda $DD00
        and #$FC
        ora #1
        sta $DD00
        inc pshows
@no:    rts

plainoff:
        lda pshows
        beq @no
        dec pshows
        ldx #0
:       lda PKEEP,x
        sta PLAIN,x
        lda PKEEP+$100,x
        sta PLAIN+$100,x
        lda PKEEP+$200,x
        sta PLAIN+$200,x
        inx
        bne :-
:       lda PKEEP+$300,x
        sta PLAIN+$300,x
        inx
        cpx #<1000
        bne :-
        ldx #39
:       lda svd018,x
        sta d018t,x
        dex
        bpl :-
        ldx #24
        lda #$80                ; the colours have to be drawn again
:       sta dtag,x
        dex
        bpl :-
        lda $DD00
        and #$FC
        ora #2
        sta $DD00
        lda #0
        sta rowt
        lda #24
        sta rowb
        jmp refresh
@no:    rts

; ---- The download ----

dlrun:  jsr boxout
        lda #0
        sta stopped
        sta llen
        sta isopen
        sta mine
        sta reason
        sta echoing
        sta got
        sta got+1
        sta got+2
        sta sized
        lda flow
        sta oldflow
        lda online
        bne :+
        ldx #m_nomodem-msgs
        jmp @early
:       inc echoing             ; Is a connection open? +++, with more than a second of silence on both sides
        lda #75
        jsr wait
        sendz s_plus
        lda #90
        jsr wait
        lda sawok
        beq @free
        sendz s_ato             ; yes: back to it
        lda #2
        jsr answer
        dec echoing
        ldx #m_busy-msgs
        jmp @early
@free:  lda #13                 ; (+++ is a command line now, and wrong)
        jsr send
        lda #25
        jsr wait
        lda #1
        sta flow
        sendz s_flow1
        lda #2
        jsr answer
        dec echoing
        cmp #1
        beq @go
        ldx #m_nohush-msgs
        cmp #0
        bne :+
        ldx #m_noanswer-msgs
        lda stopped
        beq :+
        lda #3                  ; (it may still have heard AT$FLOW=1)
        jsr boxin
        ldx #m_stopped-msgs
        jmp finish
:       lda oldflow
        sta flow
@early: txa
        pha
        lda #3
        jsr boxin
        pla
        tax
        jmp dsay

@go:    lda #3
        jsr boxin
        jsr begun               ; (in the box as well: it is what shows for a moment at the end)
        jsr plainon
        jsr begun
        sendz s_get
        ldx flen
        lda #0
        sta url,x
        sendz url
        lda #13
        jsr send
        lda #0
        sta reason
        lda #14                 ; about a minute
        jsr answer
        cmp #3
        beq dldata
        ldx #m_noanswer-msgs
        cmp #0
        bne :+
        jsr cancel
        lda stopped
        beq @fail
        ldx #m_stopped-msgs
        bne @fail
:       ldx #m_notgot-msgs
@fail:  jmp finish

; What shows at first
begun:  jsr dline
        puts t_title
        lda #0
        jsr dshow
        jsr dline
        ldx #0                  ; the name
:       lda name,x
        jsr dputc1
        inx
        cpx flen+1
        bne :-
        lda #1
        jsr dshow
        ldx #t_connect-texts
        lda #2
        jsr drow
        lda #3
        jsr dclear
        ldx #t_stop-texts
        lda #4
        jmp drow

dldata: jsr getb                ; the line feed after CONNECT
        bcc :+
        jsr idle
        lda stopped
        beq dldata
:       jsr size
        jsr pause
        ldx #m_nopause-msgs
        bcs @drop
        jsr kopen
        ldx #m_disk-msgs
        bcs @drop
        jsr release
        jmp loop
@drop:  jmp drop

; Something went wrong, message X: the modem stops, the file goes
drop:   txa
        pha
        jsr cancel
        jsr putby
        jsr kclose
        lda mine
        beq :+
        jsr kscratch
:       jsr getby
        pla
        tax
        jmp finish

putby:  ldx #38
:       lda reason,x
        sta why,x
        dex
        bpl :-
        rts
getby:  ldx #38
:       lda why,x
        sta reason,x
        dex
        bpl :-
        rts

loop:   jsr idle
        lda stopped
        beq :+
        ldx #m_stopped-msgs
        bne drop
:       lda tmr                 ; every 16 frames
        and #15
        bne :+
        jsr progress
:       jsr avail
        lda xoff                ; 3KB
        beq @end
        jsr pause
        ldx #m_nopause-msgs
        bcs drop
        lda av                  ; all but what may be the end
        sec
        sbc #TAILNC
        sta fn
        lda av+1
        sbc #0
        sta fn+1
        jsr atmost
        jsr write
        bcs @disk
        jsr release
        jmp loop
@disk:  ldx #m_disk-msgs
        bne drop

@end:   lda quiet+1             ; nothing more comes: is that the end?
        cmp #6                  ; (half a minute)
        ldx #m_noanswer-msgs
        bcs @bad
        lda quiet+1
        bne :+
        lda quiet
        cmp #20
        bcc loop
        ldx sized               ; without a size the contents could look like it: a longer wait
        bne :+
        cmp #120
        bcc loop
:       ldx #endok-ends         ; CR LF OK CR LF
        ldy #6
        jsr isend
        bcs @nook
        lda sized               ; and with a size, just there
        beq @last
        lda fn
        eor left
        sta t
        lda fn+1
        eor left+1
        ora t
        ora left+2
        bne @short
@last:  jsr write
        ldx #m_disk-msgs
        bcs @bad
        jsr kclose
        ldx #m_disk-msgs
        bcs @bad
        ldx #m_saved-msgs
        jmp finish
@nook:  ldx #endnc-ends         ; CR LF NO CARRIER CR LF
        ldy #TAILNC
        jsr isend
        bcs @loop
@lost:  ldx #m_cut-msgs
@bad:   jmp drop
@short: lda quiet               ; the end, but not all of it (or that is in the contents, and the rest is late)
        cmp #120
        bcs @lost
@loop:  jmp loop

; FN at most LEFT
atmost: lda sized
        beq @done
        lda left+2
        bne @done
        lda left
        cmp fn
        lda left+1
        sbc fn+1
        bcs @done
        lda left
        sta fn
        lda left+1
        sta fn+1
@done:  rts

; FN bytes written, and LEFT less by as many
write:  lda fn
        ora fn+1
        clc
        beq @done
        lda sized
        beq :+
        lda left
        sec
        sbc fn
        sta left
        lda left+1
        sbc fn+1
        sta left+1
        bcs :+
        dec left+2
:       jsr kwrite
        php
        jsr progress
        plp
@done:  rts

; Does what waits end in ENDS+X, Y bytes? Then carry clear, and FN what is before that
isend:  sty cnt
        stx t
        jsr avail
        ldx t
        lda av
        sec
        sbc cnt
        sta fn
        lda av+1
        sbc #0
        sta fn+1
        bcc @no                 ; (not that much there)
        lda irxw+1              ; where it would begin
        sec
        sbc cnt
        sta wp
        lda irxw+2
        sbc #0
        cmp #>RXBUF
        bcs :+
        adc #$10
:       sta wp+1
@byte:  ldy #0
        lda (wp),y
        cmp ends,x
        bne @no
        inx
        inc wp
        bne :+
        inc wp+1
        lda wp+1
        cmp #>(RXBUF+$1000)
        bcc :+
        lda #>RXBUF
        sta wp+1
:       dec cnt
        bne @byte
        clc
        rts
@no:    sec
        rts

; AT$GET ends: Control-C, and what still comes is dropped. Not if it has ended by itself
cancel: lda #0
        sta stopped
        jsr release
        jsr zero
:       jsr idle
        lda tmr
        cmp #5
        bcc :-
        lda #3
        jsr send
        jsr zero
        sta quiet
        sta quiet+1
:       jsr idle
        jsr getb
        bcc :-
        lda quiet
        cmp #50
        bcc :-
        rts

; The size, from REASON: HTTP 200, 1234 bytes
size:   ldx #0
:       lda reason,x
        beq @none
        inx
        cmp #','
        bne :-
        inx
        lda #0
        sta left
        sta left+1
        sta left+2
        inc sized
@digit: lda reason,x
        sec
        sbc #'0'
        cmp #10
        bcs @none
        pha
        jsr @twice              ; LEFT * 10 + the digit
        ldy #2
:       lda left,y
        sta n24,y
        dey
        bpl :-
        jsr @twice
        jsr @twice
        lda left
        clc
        adc n24
        sta left
        lda left+1
        adc n24+1
        sta left+1
        lda left+2
        adc n24+2
        sta left+2
        pla
        clc
        adc left
        sta left
        bcc :+
        inc left+1
        bne :+
        inc left+2
:       inx
        bne @digit
@none:  rts
@twice: asl left
        rol left+1
        rol left+2
        rts

; Line 2: what has come so far, and how much it will be
progress:
        jsr avail
        lda av                  ; (OK at the end isn't the file's)
        sta fn
        lda av+1
        sta fn+1
        jsr atmost
        jsr dline
        clc
        lda got
        adc fn
        sta n24
        lda got+1
        adc fn+1
        sta n24+1
        lda got+2
        adc #0
        sta n24+2
        jsr dnum
        lda sized
        beq @end
        puts t_of
        clc
        lda got
        adc left
        sta n24
        lda got+1
        adc left+1
        sta n24+1
        lda got+2
        adc left+2
        sta n24+2
        jsr dnum
@end:   puts t_bytes
        lda #2
        jmp dshow

; N24 in decimal
dnum:   ldx #0
        stx t2                  ; a digit has been
@digit: lda #'0'
        sta t
@sub:   lda n24
        sec
        sbc p10l,x
        pha
        lda n24+1
        sbc p10m,x
        pha
        lda n24+2
        sbc p10h,x
        bcc @less
        sta n24+2
        pla
        sta n24+1
        pla
        sta n24
        inc t
        bne @sub
@less:  pla
        pla
        lda t
        cmp #'0'
        bne @put
        cpx #7
        beq @put
        ldy t2
        beq @next
@put:   inc t2
        jsr dputc1
@next:  inx
        cpx #8
        bne @digit
        rts
dputc1: stx rc                  ; DPUTC, keeps X
        jsr dputc
        ldx rc
        rts

; The end, message X (then REASON): the modem's flow control as it was
finish: txa
        pha
        jsr release
        lda oldflow
        bne :+
        jsr putby               ; (its answer would go to REASON)
        lda #0
        sta stopped
        sta llen
        sendz s_flow0
        lda #2
        jsr answer
        jsr getby
        lda #0
        sta flow
:       jsr plainoff
        pla
        tax
dsay:   lda #3
        sta fld
        lda #0
        sta curkey              ; (the key that stopped it may still be down)
        cpx #m_disk-msgs
        beq :+
        cpx #m_notgot-msgs
        beq :+
        sta reason
:       txa
        pha
        ldx #t_title-texts
        lda #0
        jsr drow
        jsr dline
        pla
        clc
        adc #<msgs
        ldx #>msgs
        bcc :+
        inx
:       jsr dputs
        lda #1
        jsr dshow
        jsr dline
        puts reason
        lda #2
        jsr dshow
        lda #3
        jsr dclear
        ldx #t_key-texts
        lda #4
        jmp drow

        .segment "DLDATA"
; The box's fields
labl:   .lobytes t_addr, t_name, t_drive
labh:   .hibytes t_addr, t_name, t_drive
fbufl:  .lobytes url, name, drive
fbufh:  .hibytes url, name, drive
fmax:   .byte 200, 16, 2
fshow:  .byte 64, 26            ; how much of one fits, in 80 columns and 40
prowl:  .repeat 5, R
        .word PLAIN + 40 * (8 + 2 * R) + 1
        .endrepeat
p10l:   .lobytes 10000000, 1000000, 100000, 10000, 1000, 100, 10, 1
p10m:   .hibytes 10000000, 1000000, 100000, 10000, 1000, 100, 10, 1
p10h:   .bankbytes 10000000, 1000000, 100000, 10000, 1000, 100, 10, 1
bad:    .byte ":;*?=@$", $22, ","       ; (the comma last)
nbad    = * - bad
s_index: .byte "index.html"
indexl  = * - s_index
s_pw:   .byte ",P,W", 0
s_plus: .byte "+++", 0
s_ato:  .byte "ATO", 13, 0
s_flow1: .byte "AT$FLOW=1", 13, 0
s_flow0: .byte "AT$FLOW=0", 13, 0
s_get:  .byte "AT$GET=", 0
ends:
endok:  .byte 13, 10, "OK", 13, 10
endnc:  .byte 13, 10, "NO CARRIER", 13, 10
texts:
t_title: .byte " Web file to disk ", 0
t_addr: .byte "Address  ", 0
t_name: .byte "Name     ", 0
t_drive: .byte "Drive    ", 0
t_hint: .byte " RETURN next   ", $1B, " cancel ", 0
t_connect: .byte "Connecting...", 0
t_stop: .byte " RUN/STOP cancels ", 0
t_key:  .byte " Press a key ", 0
t_of:   .byte " of ", 0
t_bytes: .byte " bytes", 0
t_nodrv: .byte "(no answer)", 0
msgs:
m_saved: .byte "Saved", 0
m_nomodem: .byte "No modem", 0
m_busy: .byte "First hang up: +++ then ATH", 0
m_noanswer: .byte "The modem does not answer", 0
m_nohush: .byte "This needs an ESP-HushWiFi modem", 0
m_notgot: .byte "Not fetched:", 0
m_stopped: .byte "Stopped, nothing saved", 0
m_nopause: .byte "The modem does not pause", 0
m_disk: .byte "The drive says:", 0
m_cut:  .byte "Cut off on the way, nothing saved", 0
