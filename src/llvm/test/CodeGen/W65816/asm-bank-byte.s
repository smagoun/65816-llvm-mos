; RUN: llvm-mc -triple=w65816 -show-encoding %s | FileCheck %s
; RUN: llvm-mc -triple=w65816 -filetype=obj %s -o %t.o
; RUN: llvm-readobj -r %t.o | FileCheck %s --check-prefix=RELOC
; RUN: llvm-objdump -s --section=.text %t.o | FileCheck %s --check-prefix=BYTES
;
; `#^expr` is the bank byte of an address, zero-extended to the 16-bit
; immediate: a BANK16 relocation for a symbol, worked out for a number.

	.text
	.al
	.xl
; CHECK: lda #^far_table ; encoding: [0xa9,A,A]
; CHECK-NEXT: fixup A - offset: 1, value: far_table, kind: fixup_bank16
	lda #^far_table
; CHECK: cmp #^far_table+6 ; encoding: [0xc9,A,A]
	cmp #^far_table+6
; CHECK: ldx #^local
	ldx #^local
; CHECK: lda #0xe1
	lda #^0xe12345
local:
	rtl

; RELOC: 0x1 Unknown far_table 0x0
; RELOC: 0x4 Unknown far_table 0x6
; RELOC: 0x7 Unknown
; BYTES: a90000c9 0000a200 00a9e100 6b
