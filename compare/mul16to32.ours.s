	.file	"mul16to32.c"
	.text
	.globl	mul16to32                       ; -- Begin function mul16to32
	.type	mul16to32,@function
mul16to32:                              ; @mul16to32
; %bb.0:                                ; %entry
	rep	#0x30
	pha
	pha
	lda	0x8, s
	jsl	__umulhisi3
	ply
	sta	0x1, s
	lda	0x1, s
	ply
	rtl
.Lfunc_end0:
	.size	mul16to32, .Lfunc_end0-mul16to32
                                        ; -- End function
	.ident	"clang version 23.0.0git (https://github.com/llvm-mos/llvm-mos.git c798c31416f72b395c658b5502d281a162387ab1)"
	.section	".note.GNU-stack","",@progbits
	.addrsig
	.addrsig_sym __umulhisi3
