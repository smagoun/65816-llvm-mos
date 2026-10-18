; The `|` prefix keeps a constant that fits in a byte on the 16-bit
; absolute form: `sta |0,x` is STA abs,X (0x9D), DBR-relative, where a bare
; `sta 0,x` narrows to STA dp,X (0x95), bank 0 through D. Without it no
; abs,X under 0x100 could be written: JoeyLib's iigsIndexed.s, X a
; surface's address, stored to bank 0 instead of the surface's bank. The
; printer puts the prefixes back (`|` on an absolute constant under 0x100,
; `>` on a long one under 0x10000), so its text assembles to the same
; bytes again.
;
; RUN: llvm-mc -triple=w65816 -show-encoding %s | FileCheck %s
; RUN: llvm-mc -triple=w65816 %s | llvm-mc -triple=w65816 -show-encoding | FileCheck %s
; RUN: not llvm-mc -triple=w65816 --defsym=TOOBIG=1 %s 2>&1 | FileCheck --check-prefix=ERR %s

	.text
	rep	#0x30
	.a16
	.i16
; CHECK: sta |0x0, x {{.*}} encoding: [0x9d,0x00,0x00]
	sta	|0,x
; CHECK: lda |0x0, x {{.*}} encoding: [0xbd,0x00,0x00]
	lda	|0,x
; CHECK: sta 0x0, x {{.*}} encoding: [0x95,0x00]
	sta	0,x
; CHECK: lda |0x10 {{.*}} encoding: [0xad,0x10,0x00]
	lda	|0x10
; CHECK: sta 0x1234, y {{.*}} encoding: [0x99,0x34,0x12]
	sta	|0x1234,y
; CHECK: sta >0x71 {{.*}} encoding: [0x8f,0x71,0x00,0x00]
	sta	>0x71
.ifdef TOOBIG
; ERR: error: absolute address does not fit in 16 bits
	sta	|0x12345
.endif
