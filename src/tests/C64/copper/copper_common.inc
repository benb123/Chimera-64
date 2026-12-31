; SPDX-License-Identifier: GPL-3.0-or-later
; copper_common.inc - shared helper subroutines for Chimera-64 copper/80-col/EasyFlash tests.
; IMPORTANT: Include copper_defs.inc at the TOP of each test file, and include this file at the BOTTOM
; (after .segment "CODE" / start:) so SYS 2061 ($080D) always enters start: rather than init_common:.

; ---- Init summary, log, and targets ----
init_common:
        lda #0
        ldx #$3F
@c1:    sta TGT_BASE,x
        sta SUM_BASE,x
        dex
        bpl @c1
        ; Clear $4200-$49FF (failure log)
        lda #<LOG_BASE
        sta zp_ptr
        lda #>LOG_BASE
        sta zp_ptr+1
        ldx #8                  ; 8 pages = $0800 bytes
        ldy #0
        lda #0
@c2:    sta (zp_ptr),y
        iny
        bne @c2
        inc zp_ptr+1
        dex
        bne @c2
        lda #$CA
        sta SUM_MAGIC
        rts

; ---- Log one failure record (reads log_id..log_det; clobbers A,X,Y) ----
log_fail:
        inc SUM_FAIL_LO
        bne @nof
        inc SUM_FAIL_HI
@nof:
        lda SUM_LOG_OVF
        bne @done
        lda SUM_LOG_CNT
        cmp #$FF
        beq @ovf
        ; zp_ptr = LOG_BASE + SUM_LOG_CNT * 8
        sta zp_t0
        lda #0
        sta zp_t1
        asl zp_t0
        rol zp_t1
        asl zp_t0
        rol zp_t1
        asl zp_t0
        rol zp_t1
        lda zp_t0
        sta zp_ptr
        lda zp_t1
        clc
        adc #>LOG_BASE
        sta zp_ptr+1
        ldy #7
@cp:    lda log_id,y
        sta (zp_ptr),y
        dey
        bpl @cp
        inc SUM_LOG_CNT
        rts
@ovf:   lda #1
        sta SUM_LOG_OVF
@done:  rts

; ---- Finish test: write $D7FF = $00 if fail count == 0 else $FF, set magic $A5 ----
finish_test:
        lda #$A5
        sta SUM_MAGIC
        lda SUM_FAIL_LO
        ora SUM_FAIL_HI
        beq @pass
        lda #$FF
        jmp @wr
@pass:  lda #$00
@wr:    sta RESULT
        rts

; ---- Copper unlock: writes 'C', 'H' to $D6DF, releases hold bit ----
; Returns A = status byte read after unlock.
cl_unlock:
        lda #$43                ; 'C'
        sta CLCTRL
        lda #$48                ; 'H'
        sta CLCTRL
        lda #0
        sta CLCTRL              ; ensure queue not held
        lda CLCTRL
        rts

; ---- Send the 8-byte edit in ed_buf ($4118-$411F) to $D6DE ----
cl_send:
        ldx #0
@lp:    lda ed_buf,x
        sta CLDATA
        inx
        cpx #8
        bne @lp
        rts

; ---- Helper: send Clear All (op 3) ----
cl_clear_all:
        lda #0
        ldx #6
@z:     sta ed_buf,x
        dex
        bpl @z
        lda #3
        sta ed_op
        jmp cl_send

; ---- Wait for copper queue to drain (status bit 6 == 0) ----
; Returns C=0 if drained, C=1 on timeout. A = last status read (NOTE: clears bit 5!).
cl_wait_idle:
        ldx #0
        ldy #0
@lp:    lda CLCTRL
        pha
        and #$40
        beq @ok
        pla
        dex
        bne @lp
        dey
        bne @lp
        lda CLCTRL
        sec
        rts
@ok:    pla
        clc
        rts

; ---- Wait for copper queue to drain, accumulating bit 5 across status reads ----
; Returns A = OR of bit 5 across all reads plus final status; C=0 if drained, C=1 on timeout.
cl_wait_idle_keep_b5:
        lda #0
        sta zp_t2               ; accumulated bit 5
        ldx #0
        ldy #0
@lp:    lda CLCTRL
        sta zp_t3
        and #$20
        ora zp_t2
        sta zp_t2
        lda zp_t3
        and #$40
        beq @ok
        dex
        bne @lp
        dey
        bne @lp
        lda zp_t3
        ora zp_t2
        sec
        rts
@ok:    lda zp_t3
        ora zp_t2
        clc
        rts

; ---- Read PAL 9-bit raster atomically (handles 255->256 and 311->0 crossings) ----
; Returns A = raster low byte, Y = raster high byte (0 or 1).
read_raster:
@again:
        lda $D011
        and #$80
        sta zp_rhi
        lda $D012
        sta zp_rlo
        lda $D011
        and #$80
        cmp zp_rhi
        bne @again
        ldy #0
        lda zp_rhi
        beq @done
        ldy #1
@done:  lda zp_rlo
        rts

; ---- Wait until raster reaches target line [target .. target+3] in 9-bit PAL space ----
; Handles 255->256 crossing and avoids missing a line if a badline/DMA stalls the CPU across one line.
; Input: A = target lo, Y = target hi (0 or 1).
; Returns C=0 when matched, C=1 on timeout.
wait_raster_eq:
        sta zp_t0               ; target lo
        sty zp_t1               ; target hi (0 or 1)
        lda #0
        sta zp_t2               ; timeout lo
        sta zp_t3               ; timeout hi
@lp:    jsr read_raster         ; A = rlo, Y = rhi
        sec
        sbc zp_t0
        sta zp_ptr              ; diff lo
        tya
        sbc zp_t1               ; diff hi
        bne @next               ; must be 0 (i.e. 0 <= diff <= 255)
        lda zp_ptr
        cmp #4                  ; accept [target, target+3]
        bcc @hit
@next:  inc zp_t2
        bne @lp
        inc zp_t3
        lda zp_t3
        cmp #$40                ; generous (~16384 polls, several frames)
        bne @lp
        sec
        rts
@hit:   clc
        rts

; ---- Wait until raster is in range [lo..hi] (lo <= hi, both in 0..255, hi_bit = 0) ----
wait_line_range_lo:
        sta zp_t0               ; min line (0..255)
        sty zp_t1               ; max line (0..255)
@lp:    jsr read_raster
        cpy #0
        bne @lp
        cmp zp_t0
        bcc @lp
        cmp zp_t1
        bcc @hit
        beq @hit
        jmp @lp
@hit:   rts

; ---- Set copper read address to (A=lo, Y=hi) ----
cl_set_raddr:
        sta CLADDRL
        sty CLADDRH
        rts
