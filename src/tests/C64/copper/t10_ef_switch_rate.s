; SPDX-License-Identifier: GPL-3.0-or-later
; t10_ef_switch_rate.s - T10: Diagnostic sweep of EasyFlash cached bank switch rate under 80 columns
;
; Purpose (measurement, NOT pass/fail):
;   Switch among cached EasyFlash banks 1, 2, 3 at a fixed cycle interval N (N from 100 to 5000) for ~10s
;   (500 PAL frames) with 80 columns on, so tools/t10_sweep.py can record !w80 "too late" and "lines skipped"
;   versus N.
;
; Parameter input (set by tools/t10_sweep.py via !load 4000 <lo> <hi> before RUN, or defaults to 1000):
;   $4000-$4001  N (target cycles between switches, lo/hi, clamped to >= 100)
;
; Loop timing (at 1MHz, approximate):
;   - Switch + $8000 read + raster check + overhead: ~65 cycles
;   - Delay loop: ~5 cycles per inner tick (ldx #0 => 256*5 ~= 1280 cycles per Y)
;   - Loaded with (N - 65) / 5 (min 1)
;   (Exact achieved switches/10s stored at $4107-$4109 so the report can compute exact mean cycles/switch.)
;
; Board settings: 6510:1 (1MHz), 80 columns ON (!w80 boot on), EasyFlash cart (e.g. slot 23 eftest.crt).
; Build:
;   sh src/tests/C64/copper/build.sh
; Run:
;   python3 tools/t10_sweep.py
; Expected time: ~10s per N (~70-80s for full sweep of 7 N values).
;
; Result at $D7FF: always $00 when completed cleanly (diagnostic).
; Summary at $4100: +0 magic ($A5 done), +5/+6 frames run (lo/hi), +7/+8/+9 switches (lo/mid/hi),
;                   +10/+11 delay count used (lo/hi).

        .include "copper_defs.inc"

PARAM_LO   = TGT_BASE + 0       ; $4000
PARAM_HI   = TGT_BASE + 1       ; $4001
NUM_FRAMES = 500                ; ~10s PAL

v_flo      = $4140
v_fhi      = $4141
v_bank     = $4142
v_prev_hi  = $4143
v_dlo      = $4144
v_dhi      = $4145
v_sw0      = $4146
v_sw1      = $4147
v_sw2      = $4148
v_dum      = $4149
v_nlo      = $414A
v_nhi      = $414B

        .segment "EXEHDR"
        .word basic_end
        .word 10
        .byte $9E, "2061", 0     ; 10 SYS2061
basic_end:
        .word 0

        .segment "CODE"
start:
        .assert start = $080D, lderror, "SYS 2061 must enter start"
        sei
        ; Preserve N from $4000-$4001 BEFORE clearing summary/log!
        lda PARAM_LO
        sta v_nlo
        lda PARAM_HI
        sta v_nhi

        ; Clear summary and log ($4100-$413F only; preserve $414A-$414B!)
        lda #0
        ldx #$3F
@clr:   sta SUM_BASE,x
        dex
        bpl @clr
        lda #$CA
        sta SUM_MAGIC

        ; Default N = 1000 if 0
        lda v_nlo
        ora v_nhi
        bne @have_n
        lda #<1000
        sta v_nlo
        lda #>1000
        sta v_nhi
@have_n:
        ; Compute delay count = (N - 65) / 5 (min 1)
        lda v_nlo
        sec
        sbc #65
        sta v_dlo
        lda v_nhi
        sbc #0
        sta v_dhi
        bcs @sub_ok
        lda #1
        sta v_dlo
        lda #0
        sta v_dhi
        jmp @cnt_done
@sub_ok:
        ; Simple repeated subtraction by 5 -> quotient in zp_t0/zp_t1
        lda #0
        sta zp_t0
        sta zp_t1
@divlp: lda v_dlo
        sec
        sbc #5
        sta zp_t2
        lda v_dhi
        sbc #0
        bcc @div_end
        sta v_dhi
        lda zp_t2
        sta v_dlo
        inc zp_t0
        bne @divlp
        inc zp_t1
        jmp @divlp
@div_end:
        lda zp_t0
        ora zp_t1
        bne @nz
        lda #1
        sta zp_t0
@nz:    lda zp_t0
        sta v_dlo
        lda zp_t1
        sta v_dhi
@cnt_done:
        lda v_dlo
        sta SUM_BASE + 10
        lda v_dhi
        sta SUM_BASE + 11

        ; Enable EasyFlash 16K mode, cached banks 1-3 only
        lda #1
        sta v_bank
        sta EF_BANK
        lda #$07
        sta EF_CTRL

        lda #0
        sta v_flo
        sta v_fhi
        sta v_sw0
        sta v_sw1
        sta v_sw2
        lda #0
        sta v_prev_hi

        ; Start on line zero. D012 bit 7 stays high for lines 128..255
        ; and low for 256..311 and 0..127. Even a 5000-cycle delay can
        ; sample both phases. D011 bit 7 is high for only 3528 cycles.
@w1:    lda $D011
        bpl @w1
@w0:    lda $D011
        bmi @w0

@loop:
        ; Switch bank 1 -> 2 -> 3 -> 1 ...
        inc v_bank
        lda v_bank
        cmp #4
        bcc @bkok
        lda #1
        sta v_bank
@bkok:  sta EF_BANK
        lda $8000               ; touch bank ROM
        sta v_dum

        ; 24-bit switch counter
        inc v_sw0
        bne @dly
        inc v_sw1
        bne @dly
        inc v_sw2

@dly:   ; Delay loop: ~5 cycles per X tick (Y=1 => 256*5 ~= 1280 cycles)
        ldx v_dlo
        ldy v_dhi
        cpx #0
        beq @ycheck
@dl1:   dex
        bne @dl1
@ycheck:
        cpy #0
        beq @fchk
@dl2:   ldx #0
@dl2i:  dex
        bne @dl2i
        dey
        bne @dl2

@fchk:  ; Count falling edges at line 256.
        lda $D012
        and #$80
        tax
        cpx v_prev_hi
        beq @loop
        stx v_prev_hi
        cpx #0
        bne @loop               ; only count 1->0 edge (new frame)
        inc v_flo
        bne @fc
        inc v_fhi
@fc:    lda v_fhi
        cmp #>NUM_FRAMES
        bcc @loop
        lda v_flo
        cmp #<NUM_FRAMES
        bcc @loop

        ; Done: disable cart mapping, save counters, report pass (diagnostic)
        lda #$04
        sta EF_CTRL
        lda v_flo
        sta SUM_BASE + 5
        lda v_fhi
        sta SUM_BASE + 6
        lda v_sw0
        sta SUM_BASE + 7
        lda v_sw1
        sta SUM_BASE + 8
        lda v_sw2
        sta SUM_BASE + 9
        jsr finish_test
        cli
        rts

        .segment "CODE"
        .include "copper_common.inc"
