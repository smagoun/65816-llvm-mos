; iigsGsos.s — GS/OS class-1 dispatch wrappers.
;
; Each wrapper takes a 16-bit pointer to a class-1 parm block in A
; (the C ABI).  The dispatcher convention is:
;   PEA <parm-block-addr-low>     ; push 16-bit ptr (low half of 32-bit
;   PEA 0                         ;   long pointer; high half is 0)
;   LDX #<call-number>
;   JSL $E100A8
; Returns the call status in A (0 = success, non-zero = error code).
;
; All wrappers preserve nothing — the GS/OS dispatcher clobbers A,
; X, Y, P.  Each takes the parm-block pointer in A (i16) and pushes
; it as a 32-bit pointer (low half = the in-bank ptr, high half = 0
; for bank-0 parm blocks, which is what we always use).

	.text
	.globl gsosOpen
	.globl gsosRead
	.globl gsosWrite
	.globl gsosClose
	.globl gsosGetEOF
	.globl gsosSetEOF

; Common dispatch helper macro:  arg in A, call number in X.
; Pushes the 32-bit parm-block pointer, JSLs the dispatcher, returns
; status in A.  All wrappers below follow the same shape — copy/paste
; rather than macro because the assembler doesn't have a portable
; macro syntax we rely on.

gsosOpen:
	pha                  ; push parm-block low
	pea 0                ; push parm-block high (0 for bank 0)
	ldx #0x2010
	jsl 0xe100a8
	rtl

gsosRead:
	pha
	pea 0
	ldx #0x2012
	jsl 0xe100a8
	rtl

gsosWrite:
	pha
	pea 0
	ldx #0x2013
	jsl 0xe100a8
	rtl

gsosClose:
	pha
	pea 0
	ldx #0x2014
	jsl 0xe100a8
	rtl

gsosGetEOF:
	pha
	pea 0
	ldx #0x2019
	jsl 0xe100a8
	rtl

gsosSetEOF:
	pha
	pea 0
	ldx #0x2018
	jsl 0xe100a8
	rtl
