; Minimal GS/OS dispatcher stub at $E100A8.  Native, M=0, X=0.
; Stack at entry (after caller's PEA 0 + PHA + JSL):
;   S+1=PCL, S+2=PCH, S+3=PBR, S+4=ptr_lo, S+5=ptr_hi,
;   S+6=bank (=0), S+7=pad (=0).
; After our PHP + PHA: parm pointer is at (S+7, S+8); bank at (S+9).
; We only use the low 16 (bank-0 parm blocks).  Writes $42 to *parm
; and returns A=0.
	.text
	php                  ; save P
	pha                  ; save A (16-bit)
	lda 7, s             ; A = parm ptr offset (16-bit)
	sta 0xe4             ; DP $E4..$E5
	ldy #0               ; X=0 here, so 3-byte encoding
	sep #0x20            ; M=8 for the 1-byte store
	.a8                  ; following lda #imm8 uses 1-byte immediate
	lda #0x42
	sta (0xe4), y        ; *parm = $42
	rep #0x20            ; M=16
	.a16                 ; restore M=16 for the code that follows
	pla                  ; restore A
	plp
	lda #0               ; status = 0
	rtl
