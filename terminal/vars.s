; SPDX-License-Identifier: GPL-3.0-or-later
; vars.s - all of Chimera-VT's variables. Which module's they are: the comments.

        .include "chimera-vt.inc"

        .segment "ZEROPAGE"
ia:     .res 1                  ; the interrupt's
ix:     .res 1
ri:     .res 1                  ; its place in the frame: the row whose slot it sets next
frame:  .res 1
rxr:    .res 2                  ; the receive buffer, read here (written at irxw's operand)
tp:     .res 2                  ; the cursor row's record
gb:     .res 2                  ; and its character images
gp:     .res 2                  ; the cursor cell's image
cp:     .res 2                  ; the row's colour RAM - CELLS
rp:     .res 2                  ; a record to draw from
wp:     .res 2
sp1:    .res 2
cx:     .res 1
cy:     .res 1
ch:     .res 1
wrapn:  .res 1                  ; the next character wraps first
state:  .res 1
t:      .res 1
t2:     .res 1
rc:     .res 1
rc1:    .res 1
ra:     .res 1
rb:     .res 1
cslot:  .res 1
curcol: .res 1                  ; the colour to write with
currev: .res 1                  ; $00, $FF
curul:  .res 1
curL:   .res 1                  ; the cell byte for a left and a right character
curR:   .res 1
ecell:  .res 1                  ; erased cells': colour, reversed or not
efill:  .res 1                  ; their pixels
stop:   .res 1                  ; the scroll region
sbot:   .res 1
rowt:   .res 1                  ; the rows refresh works on
rowb:   .res 1
cnt:    .res 1
save:   .res 1
hasreu: .res 1
ul:     .res 1                  ; the UTF-8 character
uh:     .res 1
ucnt:   .res 1
ubig:   .res 1
rxn:    .res 1                  ; emitn's count
ch2:    .res 1

        .segment "BSS"
slotmap: .res 30                ; the slot of each row; then the spare ones
tags:    .res 30                ; a slot's colour, or $80: several
dtag:    .res 25                ; the same of what the colour RAM has in each row
d018t:   .res 40                ; what the interrupt writes
par:     .res 16
parl:    .res 16                ; their low bytes
npar:    .res 1
priv:    .res 1                 ; the CSI's private mark, or 0
inter:   .res 1
fg:      .res 1
bg:      .res 1
bold:    .res 1
rev:     .res 1
conceal: .res 1
scrrev:  .res 1                 ; DECSCNM
gl:      .res 1                 ; the character set in use, G0 or G1
gset:    .res 2                 ; not 0: line drawing
acs:     .res 1                 ; the one in use
awrap:   .res 1
insmode: .res 1
origin:  .res 1
appcur:  .res 1
lnm:     .res 1
curvis:  .res 1
alt:     .res 1
sv:      .res 11                ; DECSC's
altcur:  .res 2
lastch:  .res 1
rept:    .res 1                 ; REP, SU, SD: how many still
hl:      .res 1                 ; decmode's: set or reset
online:  .res 1                 ; an ACIA found
utf8:    .res 1
wide:    .res 1                 ; 1: 40 columns
how:     .res 1                 ; what draws: 0 the C64's 80 columns, 1 its 40, $80 the Chimera-64's 80
board:   .res 1                 ; the Chimera-64's 80 columns are there (bit 7, at the start: showing)
vop:     .res 1                 ; what REFRESH is for: 1 up a row, 2 down, 3 a row blank, 0 anything
tickc:   .res 1
vhi:     .res 1                 ; vdc.s's
vend:    .res 1
r39:     .res 1                 ; the VDC's as Chimera-VT found it
hasr39:  .res 1                 ; it is there
swapped: .res 1                 ; the board started it in place of a program (ESC T)
lastcol: .res 1                 ; 79 or 39
escw:    .res 1                 ; CTRL + <- pressed: X changes the width
delbs:   .res 1
echo:    .res 1
baud:    .res 1
flow:    .res 1                 ; how to ask for a pause: 0 RTS, 1 XON/XOFF
rtsoff:  .res 1                 ; asked with RTS
xoff:    .res 1                 ; asked with XOFF
xchar:   .res 1                 ; XOFF or XON to send, or 0
txw:     .res 1
txr:     .res 1
lastfr:  .res 1
bellc:   .res 1
hhead:   .res 2                 ; the scrollback: the next record, how many there are, how many fit
hcount:  .res 2
hmax:    .res 2
hview:   .res 2                 ; lines back, 0: not looking
reuk:    .res 1                 ; banks of 64KB (0: 256)
nirq:    .res 1
curkey:  .res 1
keycnt:  .res 1
mods:    .res 1                 ; bit 0 shift, 1 C=, 2 CTRL
menuon:  .res 1
dummy:   .res 4                 ; ACIA registers for when there are none
num:     .res 2
        .segment "BSS2"
txbuf:   .res 256
tabs:    .res 80
matrix:  .res 8
prevm:   .res 8
rnextl:  .res 40                ; the interrupt's next line, for $D012
rnexth:  .res 40                ; and $D011
attrs:   .res 80                ; insert and delete characters: the row's, unpacked
