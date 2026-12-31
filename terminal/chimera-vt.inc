; SPDX-License-Identifier: GPL-3.0-or-later
; chimera-vt.inc - constants, and what the modules offer each other.

        .setcpu "6502"

SETS    = $4000
MENUROW = 9                     ; the menu's box: 5 rows
MATS    = $6800
RECS    = $8000
HISTRAM = $9000
RXBUF   = $E000                 ; 4KB
ALTSAVE = $F000
ROWS    = 24                    ; the terminal's; row 24 is the status line
SPARES  = 5
CELLS   = 80                    ; in a record: where the cells' bytes start
RECWIDE = 120                   ; and its width, WIDE
txtmp   = ALTSAVE+$0C00         ; 120 bytes after the alternate screen's

XON     = $11
XOFF    = $13

conved  = txtmp+128             ; the same: a record made this width

; Keys that aren't one character (the tables' and sendkey's)
K_UP    = $80
K_DOWN  = $81
K_RIGHT = $82
K_LEFT  = $83
K_HOME  = $84
K_END   = $85
K_F1    = $86                   ; to F8, $8D
K_BTAB  = $8E
K_DELF  = $8F
K_PGUP  = $90
K_PGDN  = $91
K_LOCAL = $98                   ; from here on: the terminal's own
K_MENU  = $98
K_HUP   = $99
K_HDN   = $9A
K_CLEAR = $9B
K_ESCW  = $9C                   ; CTRL + <-

.macro  ldp ptr, val
        lda #<(val)
        sta ptr
        lda #>(val)
        sta ptr+1
.endmacro

; ---- The screen driver (screen.s) ----
;
; What the core (vt100.s) draws with: replace these for another display. The cursor is CX, CY; the driver reads them
; when told. Rows are 0 to ROWS-1 and columns 0 to LASTCOL: 79, or 39 when WIDE is 1. Any call may change A, X, Y, T, T2 and its own variables, unless
; it says otherwise.
;   scr_setpos    CX and CY have changed           scr_setcol     only CX has
;   scr_attr      FG, BG (0-15), BOLD, REV, CURUL or SCRREV have changed
;   scr_put       the character CH (CP437) at the cursor, CX moved on. Carry set: that was the last column, CX stays
;   scr_put2      CH and CH2, CX even and at most 76: plain text's fast path
;   scr_insch     A blanks inserted at the cursor, the rest of the row to the right      scr_delch  A characters deleted
;   scr_erase     the cursor's row, columns RA to RB, erased
;   scr_clrrow    row X erased (keeps X)           scr_fill       every row full of the character A
;   scr_up        rows STOP to SBOT up one, the bottom one blank; the top one to the scrollback if they are the whole
;                 screen and ALT is 0              scr_down       down one. After either: scr_setpos
;   scr_invert    every character on the screen reversed or back
;   scr_save      the screen put away              scr_restore    and back
;   scr_cursor    every frame: the cursor drawn, if CURVIS
;   scr_width      40 columns for 80 or 80 for 40: WIDE, LASTCOL changed, CX at most that
;   scr_redraw    all of it drawn again (after the scrollback)
        .global scr_setpos, scr_setcol, scr_attr, scr_put, scr_put2, scr_insch, scr_delch, scr_erase, scr_clrrow, scr_fill
        .global scr_up, scr_down, scr_invert, scr_save, scr_restore, scr_cursor, scr_redraw, scr_width

; ---- The Chimera-64's 80 columns (vdc.s): what screen.s does instead while HOW is $80 ----
        .global vput, vput2, vrowptr, vrender, vrefresh, vcursor, venter, vstart, vleave, vquit, vdma, vaway, vresume
        .global putattl, putattr, put2att, rowrec, rendrow, vicon

; ---- The core (vt100.s) ----
        .global emit                    ; A: a byte that came in
        .global emitn                   ; RXN bytes from the receive buffer: the faster way in
        .global emits                   ; SP1: a string, up to a 0, as if it came in
        .global reset, clrall

; ---- The other modules ----
        .global refresh, clrslot, recl, rech, sd018, conv, recwide, widefont            ; screen.s, for ui.s and history.s
        .global histadd, histup, histdn, histend, histhi                        ; history.s
        .global findreu, noreu, dma, dma40                                          ; reu.s
        .global findacia, setbaud, txpump, send, sends, baudl, baudh, release       ; serial.s
        .global irq, nmi, irqd, irxs, irxd, irxs2, irxd2, irxw, irxc, rtspause, rasters               ; irq.s
        .global keys, dokey, width                                             ; keyboard.s
        .global status, menu, menukey, line, out, boxin, boxout         ; ui.s
        .global dlopen, dlkey, dlinit                                           ; download.s

; ---- Variables (vars.s) ----
        .globalzp ia, ix, ri, frame, rxr, tp, gb, gp, cp, rp, wp, sp1, cx, cy, ch, wrapn, state, t, t2, rc
        .globalzp rc1, ra, rb, cslot, curcol, currev, curul, curL, curR, ecell, efill, stop, sbot, rowt, rowb
        .globalzp cnt, save, hasreu, ul, uh, ucnt, ubig, rxn, ch2
        .global slotmap, tags, dtag, d018t, par, parl, npar, priv, inter, fg, bg, bold, rev, conceal, scrrev, gl
        .global gset, acs, awrap, insmode, origin, appcur, lnm, curvis, alt, sv, altcur, lastch, hl, rept, online
        .global utf8, how, board, vop, tickc, vhi, vend, r39, hasr39, swapped, wide, lastcol, escw, delbs, echo, baud, flow, rtsoff, xoff, xchar, txw, txr, lastfr, bellc, hhead, hcount, hmax, hview, reuk
        .global nirq, curkey, keycnt, mods, menuon, dummy, num, txbuf, tabs, matrix, prevm, rnextl, rnexth
        .global attrs
