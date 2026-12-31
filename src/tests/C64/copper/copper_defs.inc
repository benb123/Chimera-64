; SPDX-License-Identifier: GPL-3.0-or-later
; copper_defs.inc - shared constants and equates ONLY (emits NO code or data bytes).
; Include this at the top of a test file; include copper_common.inc at the BOTTOM after .segment "CODE" / start:
; so that SYS 2061 ($080D) always enters start: instead of a helper routine.
;
; Memory map (kept completely clear of $0400-$07FF 40-col screen, $3000-$3FFF 80-col VIC screen/sprites,
; $8000-$BFFF EasyFlash ROML/ROMH, and $C000-$FFFF 80-col mode / I/O / KERNAL):
;   $0801-$2FFF   PRG code / data / BSS
;   $4000-$40FF   Copper RAM targets (TGT_BASE)
;   $4100-$410F   Test summary header (SUM_BASE)
;   $4200-$49FF   Failure log: up to 256 x 8-byte records (LOG_BASE)
;   $4A00-$5200   Copper list read-back scratch buffer (LIST_BUF, 2050 bytes)
;   $D7FF         Test result: $00 pass, $FF fail (written only at test end)

; ---- Hardware registers (from README.md) ----
CLADDRL = $D6DC                 ; Copper read address low  (W resets edit byte count)
CLADDRH = $D6DD                 ; Copper read address high ($00-$07; W resets edit byte count)
CLDATA  = $D6DE                 ; Copper edit write / live list read (auto-inc)
CLCTRL  = $D6DF                 ; Copper unlock ($43,$48), hold bit 0 / status read

EF_BANK = $DE00                 ; EasyFlash bank register
EF_CTRL = $DE02                 ; EasyFlash mode register ($04 off, $06 8K, $07 16K)

RESULT  = $D7FF                 ; VICE/Chimera pass ($00) / fail (non-zero)

; ---- Fixed test RAM areas ----
TGT_BASE = $4000
SUM_BASE = $4100
LOG_BASE = $4200
LIST_BUF = $4A00

SUM_MAGIC    = SUM_BASE + 0
SUM_FAIL_LO  = SUM_BASE + 1
SUM_FAIL_HI  = SUM_BASE + 2
SUM_LOG_CNT  = SUM_BASE + 3
SUM_LOG_OVF  = SUM_BASE + 4

; ---- Zero page temporaries (safe when KERNAL BASIC is idle during SYS) ----
zp_ptr  = $F7                   ; 2 bytes
zp_rlo  = $F9                   ; 1 byte
zp_rhi  = $FA                   ; 1 byte
zp_t0   = $FB                   ; 1 byte
zp_t1   = $FC                   ; 1 byte
zp_t2   = $FD                   ; 1 byte
zp_t3   = $FE                   ; 1 byte

; ---- Log staging bytes ($4110-$4117) ----
log_id   = $4110
log_sub  = $4111
log_ctx  = $4112
log_exp  = $4113
log_act  = $4114
log_ex0  = $4115
log_ex1  = $4116
log_det  = $4117

; ---- Edit staging buffer (8 bytes at $4118-$411F) ----
ed_buf   = $4118
ed_llo   = $4118
ed_lhi   = $4119
ed_cyc   = $411A
ed_alo   = $411B
ed_ahi   = $411C
ed_val   = $411D
ed_msk   = $411E
ed_op    = $411F
