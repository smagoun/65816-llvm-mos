//===-- W65816InstrInfo.td - W65816 Instruction defs -------*- tablegen -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// W65816 instruction description.  This file defines the MC-layer instruction
// encodings for the core 65816 instruction set.  DAG-selection patterns will
// be added incrementally on top of these MC instructions.
//
//===----------------------------------------------------------------------===//

include "W65816InstrFormats.td"

//===----------------------------------------------------------------------===//
// Type Profiles
//===----------------------------------------------------------------------===//
def SDT_W65816Call         : SDTypeProfile<0, -1, [SDTCisVT<0, iPTR>]>;
def SDT_W65816CallSeqStart : SDCallSeqStart<[SDTCisVT<0, i16>,
                                             SDTCisVT<1, i16>]>;
def SDT_W65816CallSeqEnd   : SDCallSeqEnd<[SDTCisVT<0, i16>, SDTCisVT<1, i16>]>;
def SDT_W65816Wrapper      : SDTypeProfile<1, 1, [SDTCisSameAs<0, 1>,
                                                  SDTCisPtrTy<0>]>;
def SDT_W65816Cmp          : SDTypeProfile<0, 2, [SDTCisSameAs<0, 1>,
                                                  SDTCisInt<0>]>;
// (CMP allows both i16 and i8 operands.)
def SDT_W65816BrCC         : SDTypeProfile<0, 2, [SDTCisVT<0, OtherVT>,
                                                  SDTCisVT<1, i8>]>;

//===----------------------------------------------------------------------===//
// W65816-specific SDNodes
//===----------------------------------------------------------------------===//
def W65816retglue : SDNode<"W65816ISD::RET_GLUE", SDTNone,
                           [SDNPHasChain, SDNPOptInGlue, SDNPVariadic]>;

def W65816call    : SDNode<"W65816ISD::CALL", SDT_W65816Call,
                           [SDNPHasChain, SDNPOutGlue, SDNPOptInGlue,
                            SDNPVariadic]>;

def W65816callseq_start :
    SDNode<"ISD::CALLSEQ_START", SDT_W65816CallSeqStart,
           [SDNPHasChain, SDNPOutGlue]>;
def W65816callseq_end :
    SDNode<"ISD::CALLSEQ_END",   SDT_W65816CallSeqEnd,
           [SDNPHasChain, SDNPOptInGlue, SDNPOutGlue]>;

def W65816Wrapper : SDNode<"W65816ISD::Wrapper", SDT_W65816Wrapper>;

// Comparison: produces a Glue value (carrying processor flags).
def W65816cmp  : SDNode<"W65816ISD::CMP",   SDT_W65816Cmp,  [SDNPOutGlue]>;
// Conditional branch: takes (Chain, Dest, CC, Glue from CMP).
def W65816brcc : SDNode<"W65816ISD::BR_CC", SDT_W65816BrCC,
                        [SDNPHasChain, SDNPInGlue]>;

//===----------------------------------------------------------------------===//
// Pseudo Instructions
//===----------------------------------------------------------------------===//

let Defs = [SP], Uses = [SP] in {
def ADJCALLSTACKDOWN : W65816Pseudo<(outs),
                                    (ins i16imm:$amt1, i16imm:$amt2),
                                    "# ADJCALLSTACKDOWN $amt1 $amt2",
                                    [(W65816callseq_start timm:$amt1,
                                                          timm:$amt2)]>;
def ADJCALLSTACKUP   : W65816Pseudo<(outs),
                                    (ins i16imm:$amt1, i16imm:$amt2),
                                    "# ADJCALLSTACKUP $amt1 $amt2",
                                    [(W65816callseq_end timm:$amt1,
                                                        timm:$amt2)]>;
}

let isReMaterializable = 1 in
def ADDframe : W65816Pseudo<(outs PtrRegs:$dst),
                            (ins i16imm:$base, i16imm:$offset),
                            "# ADDframe PSEUDO", []>;

// The retglue node lowers directly to RTL (see Returns section below).
// No separate RET pseudo — the real MC instruction handles the pattern.

//===----------------------------------------------------------------------===//
// Codegen pseudos that expand to MC instructions in the AsmPrinter.
//
// These pseudos carry DAG patterns with explicit output operands so the
// generic code generator can allocate them; the MC-layer instructions they
// expand to have the opcode encoding but no virtual output (the result lives
// in the implicit A register).  W65816AsmPrinter::emitInstruction maps each
// pseudo here to its real MC counterpart.
//===----------------------------------------------------------------------===//

let isAsCheapAsAMove = 1, isReMaterializable = 1,
    hasSideEffects = 0, mayLoad = 0, mayStore = 0 in {
def LDAi16imm : W65816Pseudo<(outs Acc16:$dst), (ins i16imm:$imm),
                             "# LDAi16imm $dst, $imm",
                             [(set Acc16:$dst, (i16 imm:$imm))]>;
def LDAi8imm  : W65816Pseudo<(outs Acc8:$dst), (ins i8imm:$imm),
                             "# LDAi8imm $dst, $imm",
                             [(set Acc8:$dst, (i8 imm:$imm))]>;
}

// Materialise a 16-bit address (global / external symbol) into A.  Same
// pseudo as for an immediate constant — it expands to LDA_Imm16 with the
// symbol as the operand, which the MC encoder turns into a fixup_16.
def : Pat<(i16 (W65816Wrapper tglobaladdr:$g)),
          (LDAi16imm tglobaladdr:$g)>;
def : Pat<(i16 (W65816Wrapper texternalsym:$s)),
          (LDAi16imm texternalsym:$s)>;

// 8-bit add/sub of an immediate.
let Constraints = "$src = $dst",
    hasSideEffects = 0, mayLoad = 0, mayStore = 0 in {
def ADCi8imm : W65816Pseudo<(outs Acc8:$dst),
                            (ins Acc8:$src, i8imm:$imm),
                            "# ADCi8imm $dst, $src, $imm",
                            [(set Acc8:$dst, (add Acc8:$src, imm:$imm))]>;
def SBCi8imm : W65816Pseudo<(outs Acc8:$dst),
                            (ins Acc8:$src, i8imm:$imm),
                            "# SBCi8imm $dst, $src, $imm",
                            [(set Acc8:$dst, (sub Acc8:$src, imm:$imm))]>;
def ANDi8imm : W65816Pseudo<(outs Acc8:$dst),
                            (ins Acc8:$src, i8imm:$imm),
                            "# ANDi8imm $dst, $src, $imm",
                            [(set Acc8:$dst, (and Acc8:$src, imm:$imm))]>;
def ORAi8imm : W65816Pseudo<(outs Acc8:$dst),
                            (ins Acc8:$src, i8imm:$imm),
                            "# ORAi8imm $dst, $src, $imm",
                            [(set Acc8:$dst, (or Acc8:$src, imm:$imm))]>;
def EORi8imm : W65816Pseudo<(outs Acc8:$dst),
                            (ins Acc8:$src, i8imm:$imm),
                            "# EORi8imm $dst, $src, $imm",
                            [(set Acc8:$dst, (xor Acc8:$src, imm:$imm))]>;
}

// 8-bit load / store via a 16-bit absolute address.
let mayLoad = 1, hasSideEffects = 0, mayStore = 0 in {
def LDA8abs : W65816Pseudo<(outs Acc8:$dst), (ins i32imm:$addr),
                           "# LDA8abs $dst, $addr", []>;
}
let mayStore = 1, hasSideEffects = 0, mayLoad = 0 in {
def STA8abs : W65816Pseudo<(outs), (ins Acc8:$src, i32imm:$addr),
                           "# STA8abs $src, $addr", []>;
}
def : Pat<(i8 (load (W65816Wrapper tglobaladdr:$g))),
          (LDA8abs tglobaladdr:$g)>;
def : Pat<(i8 (load (W65816Wrapper texternalsym:$s))),
          (LDA8abs texternalsym:$s)>;
def : Pat<(store Acc8:$src, (W65816Wrapper tglobaladdr:$g)),
          (STA8abs Acc8:$src, tglobaladdr:$g)>;
def : Pat<(store Acc8:$src, (W65816Wrapper texternalsym:$s)),
          (STA8abs Acc8:$src, texternalsym:$s)>;

// Load 16 bits via a 16-bit absolute address.  Currently only matches
// loads from a Wrapper(global); direct constant-pointer loads come once
// we add an addressing-mode complex pattern.
let mayLoad = 1, hasSideEffects = 0, mayStore = 0 in {
def LDAabs : W65816Pseudo<(outs Acc16:$dst), (ins i32imm:$addr),
                          "# LDAabs $dst, $addr", []>;
}
def : Pat<(i16 (load (W65816Wrapper tglobaladdr:$g))),
          (LDAabs tglobaladdr:$g)>;
def : Pat<(i16 (load (W65816Wrapper texternalsym:$s))),
          (LDAabs texternalsym:$s)>;

// Store 16 bits to a 16-bit absolute address.
let mayStore = 1, hasSideEffects = 0, mayLoad = 0 in {
def STAabs : W65816Pseudo<(outs), (ins Acc16:$src, i32imm:$addr),
                          "# STAabs $src, $addr", []>;
}
def : Pat<(store Acc16:$src, (W65816Wrapper tglobaladdr:$g)),
          (STAabs Acc16:$src, tglobaladdr:$g)>;
def : Pat<(store Acc16:$src, (W65816Wrapper texternalsym:$s)),
          (STAabs Acc16:$src, texternalsym:$s)>;

// 16-bit ADD: expands to CLC + ADC_Imm16.  The 65816 ADC sums with the
// carry flag, so a clean add needs CLC first.  Constraints tie the
// source and dest to A — there is only one Acc16 register so this is
// implicit, but stating it lets the register allocator coalesce
// without needing a COPY.
let Constraints = "$src = $dst",
    hasSideEffects = 0, mayLoad = 0, mayStore = 0 in {
def ADCi16imm : W65816Pseudo<(outs Acc16:$dst),
                             (ins Acc16:$src, i16imm:$imm),
                             "# ADCi16imm $dst, $src, $imm",
                             [(set Acc16:$dst,
                                   (add Acc16:$src, imm:$imm))]>;
def SBCi16imm : W65816Pseudo<(outs Acc16:$dst),
                             (ins Acc16:$src, i16imm:$imm),
                             "# SBCi16imm $dst, $src, $imm",
                             [(set Acc16:$dst,
                                   (sub Acc16:$src, imm:$imm))]>;
}

// ADC/SBC from a 16-bit absolute address.  Folds a load on the
// right-hand side of an add/sub into the carry-arithmetic op.
let Constraints = "$src = $dst",
    hasSideEffects = 0, mayLoad = 1, mayStore = 0 in {
def ADCabs : W65816Pseudo<(outs Acc16:$dst),
                          (ins Acc16:$src, i32imm:$addr),
                          "# ADCabs $dst, $src, $addr", []>;
def SBCabs : W65816Pseudo<(outs Acc16:$dst),
                          (ins Acc16:$src, i32imm:$addr),
                          "# SBCabs $dst, $src, $addr", []>;
}
def : Pat<(add Acc16:$src,
              (i16 (load (W65816Wrapper tglobaladdr:$g)))),
          (ADCabs Acc16:$src, tglobaladdr:$g)>;
def : Pat<(add Acc16:$src,
              (i16 (load (W65816Wrapper texternalsym:$s)))),
          (ADCabs Acc16:$src, texternalsym:$s)>;
def : Pat<(sub Acc16:$src,
              (i16 (load (W65816Wrapper tglobaladdr:$g)))),
          (SBCabs Acc16:$src, tglobaladdr:$g)>;
def : Pat<(sub Acc16:$src,
              (i16 (load (W65816Wrapper texternalsym:$s)))),
          (SBCabs Acc16:$src, texternalsym:$s)>;

// (add Acc16, Acc16) — same value added to itself, equivalent to a 1-bit
// left shift.  Pattern needs a tied input so the result lands in A.
let Constraints = "$src = $dst",
    hasSideEffects = 0, mayLoad = 0, mayStore = 0 in {
def ASLA16 : W65816Pseudo<(outs Acc16:$dst), (ins Acc16:$src),
                          "# ASLA16 $dst, $src",
                          [(set Acc16:$dst, (add Acc16:$src, Acc16:$src))]>;
}
// 1-bit shift left of the accumulator: shl x, 1.
def : Pat<(shl Acc16:$src, (i16 1)), (ASLA16 Acc16:$src)>;

// 1-bit logical shift right.  Pseudo because the MC LSR_A has no
// virtual output operand.
let Constraints = "$src = $dst",
    hasSideEffects = 0, mayLoad = 0, mayStore = 0 in {
def LSRA16 : W65816Pseudo<(outs Acc16:$dst), (ins Acc16:$src),
                          "# LSRA16 $dst, $src",
                          [(set Acc16:$dst, (srl Acc16:$src, (i16 1)))]>;
def ASLA8  : W65816Pseudo<(outs Acc8:$dst), (ins Acc8:$src),
                          "# ASLA8 $dst, $src",
                          [(set Acc8:$dst, (shl Acc8:$src, (i8 1)))]>;
def LSRA8  : W65816Pseudo<(outs Acc8:$dst), (ins Acc8:$src),
                          "# LSRA8 $dst, $src",
                          [(set Acc8:$dst, (srl Acc8:$src, (i8 1)))]>;
// Signed shift right by 1: copy A's high bit into carry, then ROR
// to bring it back into A's high bit while halving the rest.  The
// AsmPrinter expands this to the 4-instruction PHA;ASL;PLA;ROR
// sequence.
def ASRA16 : W65816Pseudo<(outs Acc16:$dst), (ins Acc16:$src),
                          "# ASRA16 $dst, $src",
                          [(set Acc16:$dst, (sra Acc16:$src, (i16 1)))]> {
  let Constraints = "$src = $dst";
}
}

// Shifts by small constants — unroll into 2-4 single-bit shifts.
// Anything beyond 4 bits would benefit from a loop or a XBA-and-mask
// trick; left for a future peephole.
def : Pat<(shl Acc16:$src, (i16 2)), (ASLA16 (ASLA16 Acc16:$src))>;
def : Pat<(shl Acc16:$src, (i16 3)),
          (ASLA16 (ASLA16 (ASLA16 Acc16:$src)))>;
def : Pat<(shl Acc16:$src, (i16 4)),
          (ASLA16 (ASLA16 (ASLA16 (ASLA16 Acc16:$src))))>;

def : Pat<(srl Acc16:$src, (i16 2)), (LSRA16 (LSRA16 Acc16:$src))>;
def : Pat<(srl Acc16:$src, (i16 3)),
          (LSRA16 (LSRA16 (LSRA16 Acc16:$src)))>;
def : Pat<(srl Acc16:$src, (i16 4)),
          (LSRA16 (LSRA16 (LSRA16 (LSRA16 Acc16:$src))))>;

// Increment / decrement of A by 1.  Match `(add x, 1)` and `(add x, -1)`
// (LLVM canonicalises sub-by-1 to add-by-(-1)).
let Constraints = "$src = $dst",
    hasSideEffects = 0, mayLoad = 0, mayStore = 0 in {
def INA_PSEUDO : W65816Pseudo<(outs Acc16:$dst), (ins Acc16:$src),
                              "# INA_PSEUDO $dst, $src",
                              [(set Acc16:$dst, (add Acc16:$src, (i16 1)))]>;
def DEA_PSEUDO : W65816Pseudo<(outs Acc16:$dst), (ins Acc16:$src),
                              "# DEA_PSEUDO $dst, $src",
                              [(set Acc16:$dst, (add Acc16:$src, (i16 -1)))]>;
def INA_PSEUDO8 : W65816Pseudo<(outs Acc8:$dst), (ins Acc8:$src),
                               "# INA_PSEUDO8 $dst, $src",
                               [(set Acc8:$dst, (add Acc8:$src, (i8 1)))]>;
def DEA_PSEUDO8 : W65816Pseudo<(outs Acc8:$dst), (ins Acc8:$src),
                               "# DEA_PSEUDO8 $dst, $src",
                               [(set Acc8:$dst, (add Acc8:$src, (i8 -1)))]>;
}

// Two's-complement negation: `0 - x` → `EOR #$FFFF; INC A` (i.e.
// bitwise-not then add 1).  Catches (sub 0, x) which LLVM uses for
// `-x` and the `abs` intrinsic.
let Constraints = "$src = $dst",
    hasSideEffects = 0, mayLoad = 0, mayStore = 0 in {
def NEGA16 : W65816Pseudo<(outs Acc16:$dst), (ins Acc16:$src),
                          "# NEGA16 $dst, $src",
                          [(set Acc16:$dst, (sub (i16 0), Acc16:$src))]>;
}

// Bitwise NOT pattern moved below EORi16imm definition.

// 16-bit bitwise ops: AND / OR / XOR against an immediate or memory
// operand.  Same shape as ADCi16imm / ADCabs minus the carry prefix
// (these don't read/write the carry flag).
let Constraints = "$src = $dst",
    hasSideEffects = 0, mayLoad = 0, mayStore = 0 in {
def ANDi16imm : W65816Pseudo<(outs Acc16:$dst),
                             (ins Acc16:$src, i16imm:$imm),
                             "# ANDi16imm $dst, $src, $imm",
                             [(set Acc16:$dst,
                                   (and Acc16:$src, imm:$imm))]>;
def ORAi16imm : W65816Pseudo<(outs Acc16:$dst),
                             (ins Acc16:$src, i16imm:$imm),
                             "# ORAi16imm $dst, $src, $imm",
                             [(set Acc16:$dst,
                                   (or Acc16:$src, imm:$imm))]>;
def EORi16imm : W65816Pseudo<(outs Acc16:$dst),
                             (ins Acc16:$src, i16imm:$imm),
                             "# EORi16imm $dst, $src, $imm",
                             [(set Acc16:$dst,
                                   (xor Acc16:$src, imm:$imm))]>;
}
let Constraints = "$src = $dst",
    hasSideEffects = 0, mayLoad = 1, mayStore = 0 in {
def ANDabs : W65816Pseudo<(outs Acc16:$dst),
                          (ins Acc16:$src, i32imm:$addr),
                          "# ANDabs $dst, $src, $addr", []>;
def ORAabs : W65816Pseudo<(outs Acc16:$dst),
                          (ins Acc16:$src, i32imm:$addr),
                          "# ORAabs $dst, $src, $addr", []>;
def EORabs : W65816Pseudo<(outs Acc16:$dst),
                          (ins Acc16:$src, i32imm:$addr),
                          "# EORabs $dst, $src, $addr", []>;
}
def : Pat<(and Acc16:$src, (i16 (load (W65816Wrapper tglobaladdr:$g)))),
          (ANDabs Acc16:$src, tglobaladdr:$g)>;
def : Pat<(or  Acc16:$src, (i16 (load (W65816Wrapper tglobaladdr:$g)))),
          (ORAabs Acc16:$src, tglobaladdr:$g)>;
def : Pat<(xor Acc16:$src, (i16 (load (W65816Wrapper tglobaladdr:$g)))),
          (EORabs Acc16:$src, tglobaladdr:$g)>;

// Bitwise NOT: x ^ 0xFFFF.  LLVM lowers `~x` and i1 inversion through
// this; emit a single EOR #$FFFF via the bitwise pseudo above.
def : Pat<(xor Acc16:$src, (i16 -1)),
          (EORi16imm Acc16:$src, 0xFFFF)>;

// Frame-index loads/stores: take a FrameIndex + offset (packed into a
// single MIOperandInfo) and expand (in eliminateFrameIndex) into an
// LDA / STA d,S with the offset baked in.  Used by LowerFormalArguments
// to read stack-passed arguments and by spill/reload via
// storeRegToStackSlot.
def memfi : Operand<i16> {
  let MIOperandInfo = (ops i32imm, i32imm);
  let PrintMethod   = "printFrameMem";
}

let mayLoad = 1, hasSideEffects = 0, mayStore = 0 in {
def LDAfi : W65816Pseudo<(outs Acc16:$dst), (ins memfi:$addr),
                         "# LDAfi $dst, $addr", []>;
}
let mayStore = 1, hasSideEffects = 0, mayLoad = 0 in {
def STAfi : W65816Pseudo<(outs),
                         (ins Acc16:$src, memfi:$addr),
                         "# STAfi $src, $addr", []>;
}

// ComplexPattern bridging FrameIndex SDValues to memfi.  See
// SelectFrameIndex in W65816ISelDAGToDAG.cpp.
def addr_fi : ComplexPattern<i16, 2, "SelectFrameIndex", [frameindex]>;

def : Pat<(i16 (load addr_fi:$addr)),
          (LDAfi addr_fi:$addr)>;
def : Pat<(store Acc16:$src, addr_fi:$addr),
          (STAfi Acc16:$src, addr_fi:$addr)>;

// Frame-index folding into ADC / SBC / AND / ORA / EOR / CMP.  Same
// shape as the *abs variants but the second operand is a stack slot.
let Constraints = "$src = $dst",
    hasSideEffects = 0, mayLoad = 1, mayStore = 0 in {
def ADCfi : W65816Pseudo<(outs Acc16:$dst), (ins Acc16:$src, memfi:$addr),
                         "# ADCfi $dst, $src, $addr", []>;
def SBCfi : W65816Pseudo<(outs Acc16:$dst), (ins Acc16:$src, memfi:$addr),
                         "# SBCfi $dst, $src, $addr", []>;
def ANDfi : W65816Pseudo<(outs Acc16:$dst), (ins Acc16:$src, memfi:$addr),
                         "# ANDfi $dst, $src, $addr", []>;
def ORAfi : W65816Pseudo<(outs Acc16:$dst), (ins Acc16:$src, memfi:$addr),
                         "# ORAfi $dst, $src, $addr", []>;
def EORfi : W65816Pseudo<(outs Acc16:$dst), (ins Acc16:$src, memfi:$addr),
                         "# EORfi $dst, $src, $addr", []>;
}
let hasSideEffects = 0, mayLoad = 1, mayStore = 0, Defs = [P] in {
def CMPfi : W65816Pseudo<(outs), (ins Acc16:$lhs, memfi:$addr),
                         "# CMPfi $lhs, $addr", []>;
}
def : Pat<(add Acc16:$src, (i16 (load addr_fi:$addr))),
          (ADCfi Acc16:$src, addr_fi:$addr)>;
def : Pat<(sub Acc16:$src, (i16 (load addr_fi:$addr))),
          (SBCfi Acc16:$src, addr_fi:$addr)>;
def : Pat<(and Acc16:$src, (i16 (load addr_fi:$addr))),
          (ANDfi Acc16:$src, addr_fi:$addr)>;
def : Pat<(or  Acc16:$src, (i16 (load addr_fi:$addr))),
          (ORAfi Acc16:$src, addr_fi:$addr)>;
def : Pat<(xor Acc16:$src, (i16 (load addr_fi:$addr))),
          (EORfi Acc16:$src, addr_fi:$addr)>;
def : Pat<(W65816cmp Acc16:$lhs, (i16 (load addr_fi:$addr))),
          (CMPfi Acc16:$lhs, addr_fi:$addr)>;

// Zero-extending byte load: 16-bit LDA reads two bytes (the byte we want
// plus the next byte), then mask the high byte with AND #$00FF.  Reads
// one byte past the source — fine for standalone bytes in the bank-0
// data area but caller must ensure addr+1 is safe to read.  A future
// optimisation could use SEP/REP transitions to do a true 8-bit load.
def : Pat<(i16 (zextloadi8 (W65816Wrapper tglobaladdr:$g))),
          (ANDi16imm (LDAabs tglobaladdr:$g), 0xFF)>;
def : Pat<(i16 (zextloadi8 (W65816Wrapper texternalsym:$s))),
          (ANDi16imm (LDAabs texternalsym:$s), 0xFF)>;

// CMP / branches.  CMP sets the flags via the W65816cmp SDNode (glue
// out); the W65816brcc node consumes the glue and dispatches to the
// right Bxx instruction by condition code.
let hasSideEffects = 0, mayLoad = 0, mayStore = 0, Defs = [P] in {
def CMPi16imm : W65816Pseudo<(outs), (ins Acc16:$lhs, i16imm:$rhs),
                             "# CMPi16imm $lhs, $rhs",
                             [(W65816cmp Acc16:$lhs, (i16 imm:$rhs))]>;
def CMPi8imm  : W65816Pseudo<(outs), (ins Acc8:$lhs, i8imm:$rhs),
                             "# CMPi8imm $lhs, $rhs",
                             [(W65816cmp Acc8:$lhs, (i8 imm:$rhs))]>;
}
let hasSideEffects = 0, mayLoad = 1, mayStore = 0, Defs = [P] in {
def CMPabs : W65816Pseudo<(outs), (ins Acc16:$lhs, i32imm:$addr),
                          "# CMPabs $lhs, $addr", []>;
}
def : Pat<(W65816cmp Acc16:$lhs,
              (i16 (load (W65816Wrapper tglobaladdr:$g)))),
          (CMPabs Acc16:$lhs, tglobaladdr:$g)>;
def : Pat<(W65816cmp Acc16:$lhs,
              (i16 (load (W65816Wrapper texternalsym:$s)))),
          (CMPabs Acc16:$lhs, texternalsym:$s)>;

// Two-Acc16 ops: deferred — needs proper frame setup so the register
// allocator can spill one operand to a local stack slot.  Without
// reserved frame space, the spill goes to a negative SP offset and
// eliminateFrameIndex bails.  See SESSION_STATE §6 for the
// dependency chain.

// (memory inc/dec patterns moved below INC_Abs/DEC_Abs defs.)

// (Branch patterns moved below the Real Instructions section since
// they reference instruction defs.)

//===----------------------------------------------------------------------===//
// Real Instructions
//
// Opcodes taken from the WDC W65C816S data sheet.  Instructions whose size
// depends on the M or X bits exist in two variants (Imm8 / Imm16) and carry
// TSFlags bits indicating which processor mode they assume; the REP/SEP
// scheduling pass uses those to verify/insert mode transitions.
//
// Disassembler note: for every opcode that has both an _Imm8 and an _Imm16
// form (LDA/LDX/LDY/ADC/SBC/CMP/AND/ORA/EOR/BIT/CPX/CPY), the two forms share
// the same opcode byte but differ in operand width according to M/X mode.
// The scaffold disassembler only consults the default "W65816" decoder
// table, so we push the _Imm8 variants into namespaces "W65816MHigh" /
// "W65816XHigh".  That keeps only one variant per opcode in the default
// table (the 3-byte _Imm16 form for M-dependent insns, and the 3-byte
// _Imm16 form for X-dependent insns), so `llvm-objdump -d` always decodes
// these as 16-bit immediates until the mode-aware decoder lands.
//===----------------------------------------------------------------------===//

//---------------------------------------------------------------- CPU control
def NOP : InstImplied<0xEA, "nop"> {
  let mayLoad = 0; let mayStore = 0; let hasSideEffects = 0;
}

def REP : InstImm8<0xC2, "rep"> {
  let hasSideEffects = 1;
  let mayLoad = 0; let mayStore = 0;
}
def SEP : InstImm8<0xE2, "sep"> {
  let hasSideEffects = 1;
  let mayLoad = 0; let mayStore = 0;
}

def CLC : InstImplied<0x18, "clc"> { let mayLoad = 0; let mayStore = 0; }
def SEC : InstImplied<0x38, "sec"> { let mayLoad = 0; let mayStore = 0; }
def CLI : InstImplied<0x58, "cli"> { let mayLoad = 0; let mayStore = 0; }
def SEI : InstImplied<0x78, "sei"> { let mayLoad = 0; let mayStore = 0; }
def CLD : InstImplied<0xD8, "cld"> { let mayLoad = 0; let mayStore = 0; }
def SED : InstImplied<0xF8, "sed"> { let mayLoad = 0; let mayStore = 0; }
def CLV : InstImplied<0xB8, "clv"> { let mayLoad = 0; let mayStore = 0; }

def XCE : InstImplied<0xFB, "xce"> { let mayLoad = 0; let mayStore = 0; }
def XBA : InstImplied<0xEB, "xba"> { let mayLoad = 0; let mayStore = 0; }

def WAI : InstImplied<0xCB, "wai">;
def STP : InstImplied<0xDB, "stp">;

//---------------------------------------------------------------- LDA (load A)
// The `_Imm8` forms of the mode-dependent load/arith/compare ops are
// marked isCodeGenOnly so the asm matcher never picks them — our
// AsmParser has no way to know the current M/X bits, so it always
// reaches for the _Imm16 form.  Codegen can still select _Imm8
// explicitly once we have 8-bit patterns.
def LDA_Imm8  : InstImm8<0xA9, "lda">  { let MHigh = 1; let DecoderNamespace = "W65816MHigh"; let isCodeGenOnly = 1; }
def LDA_Imm16 : InstImm16<0xA9, "lda"> { let MLow  = 1; }
def LDA_DP    : InstDP<0xA5, "lda">;
def LDA_Abs   : InstAbs<0xAD, "lda">;
def LDA_Long  : InstAbsLong<0xAF, "lda">;
def LDA_DPX   : InstDPX<0xB5, "lda">;
def LDA_AbsX  : InstAbsX<0xBD, "lda">;
def LDA_AbsY  : InstAbsY<0xB9, "lda">;

//---------------------------------------------------------------- STA (store A)
def STA_DP   : InstDP<0x85, "sta">;
def STA_Abs  : InstAbs<0x8D, "sta">;
def STA_Long : InstAbsLong<0x8F, "sta">;
def STA_DPX  : InstDPX<0x95, "sta">;
def STA_AbsX : InstAbsX<0x9D, "sta">;
def STA_AbsY : InstAbsY<0x99, "sta">;

//---------------------------------------------------------------- LDX (load X)
def LDX_Imm8  : InstImm8<0xA2, "ldx">  { let XHigh = 1; let DecoderNamespace = "W65816XHigh"; let isCodeGenOnly = 1; }
def LDX_Imm16 : InstImm16<0xA2, "ldx"> { let XLow  = 1; }
def LDX_DP    : InstDP<0xA6, "ldx">;
def LDX_Abs   : InstAbs<0xAE, "ldx">;
def LDX_DPY   : InstDPY<0xB6, "ldx">;
def LDX_AbsY  : InstAbsY<0xBE, "ldx">;

//---------------------------------------------------------------- STX (store X)
def STX_DP  : InstDP<0x86, "stx">;
def STX_Abs : InstAbs<0x8E, "stx">;
def STX_DPY : InstDPY<0x96, "stx">;

//---------------------------------------------------------------- LDY (load Y)
def LDY_Imm8  : InstImm8<0xA0, "ldy">  { let XHigh = 1; let DecoderNamespace = "W65816XHigh"; let isCodeGenOnly = 1; }
def LDY_Imm16 : InstImm16<0xA0, "ldy"> { let XLow  = 1; }
def LDY_DP    : InstDP<0xA4, "ldy">;
def LDY_Abs   : InstAbs<0xAC, "ldy">;
def LDY_DPX   : InstDPX<0xB4, "ldy">;
def LDY_AbsX  : InstAbsX<0xBC, "ldy">;

//---------------------------------------------------------------- STY (store Y)
def STY_DP  : InstDP<0x84, "sty">;
def STY_Abs : InstAbs<0x8C, "sty">;
def STY_DPX : InstDPX<0x94, "sty">;

//------------------------------------------------------------------------- ADC
def ADC_Imm8  : InstImm8<0x69, "adc">  { let MHigh = 1; let DecoderNamespace = "W65816MHigh"; let isCodeGenOnly = 1; }
def ADC_Imm16 : InstImm16<0x69, "adc"> { let MLow  = 1; }
def ADC_DP    : InstDP<0x65, "adc">;
def ADC_Abs   : InstAbs<0x6D, "adc">;
def ADC_DPX   : InstDPX<0x75, "adc">;
def ADC_AbsX  : InstAbsX<0x7D, "adc">;
def ADC_AbsY  : InstAbsY<0x79, "adc">;

//------------------------------------------------------------------------- SBC
def SBC_Imm8  : InstImm8<0xE9, "sbc">  { let MHigh = 1; let DecoderNamespace = "W65816MHigh"; let isCodeGenOnly = 1; }
def SBC_Imm16 : InstImm16<0xE9, "sbc"> { let MLow  = 1; }
def SBC_DP    : InstDP<0xE5, "sbc">;
def SBC_Abs   : InstAbs<0xED, "sbc">;
def SBC_DPX   : InstDPX<0xF5, "sbc">;
def SBC_AbsX  : InstAbsX<0xFD, "sbc">;
def SBC_AbsY  : InstAbsY<0xF9, "sbc">;

//------------------------------------------------------------------------- CMP
def CMP_Imm8  : InstImm8<0xC9, "cmp">  { let MHigh = 1; let mayLoad=0; let mayStore=0; let DecoderNamespace = "W65816MHigh"; let isCodeGenOnly = 1; }
def CMP_Imm16 : InstImm16<0xC9, "cmp"> { let MLow  = 1; let mayLoad=0; let mayStore=0; }
def CMP_DP    : InstDP<0xC5, "cmp">    { let mayStore = 0; }
def CMP_Abs   : InstAbs<0xCD, "cmp">   { let mayStore = 0; }
def CMP_DPX   : InstDPX<0xD5, "cmp">   { let mayStore = 0; }
def CMP_AbsX  : InstAbsX<0xDD, "cmp">  { let mayStore = 0; }
def CMP_AbsY  : InstAbsY<0xD9, "cmp">  { let mayStore = 0; }

//---------------------------------------------------------------- CPX/CPY
def CPX_Imm8  : InstImm8<0xE0, "cpx">  { let XHigh = 1; let mayLoad=0; let mayStore=0; let DecoderNamespace = "W65816XHigh"; let isCodeGenOnly = 1; }
def CPX_Imm16 : InstImm16<0xE0, "cpx"> { let XLow  = 1; let mayLoad=0; let mayStore=0; }
def CPX_DP    : InstDP<0xE4, "cpx">    { let mayStore = 0; }
def CPX_Abs   : InstAbs<0xEC, "cpx">   { let mayStore = 0; }
def CPY_Imm8  : InstImm8<0xC0, "cpy">  { let XHigh = 1; let mayLoad=0; let mayStore=0; let DecoderNamespace = "W65816XHigh"; let isCodeGenOnly = 1; }
def CPY_Imm16 : InstImm16<0xC0, "cpy"> { let XLow  = 1; let mayLoad=0; let mayStore=0; }
def CPY_DP    : InstDP<0xC4, "cpy">    { let mayStore = 0; }
def CPY_Abs   : InstAbs<0xCC, "cpy">   { let mayStore = 0; }

//---------------------------------------------------------------- AND/ORA/EOR
def AND_Imm8  : InstImm8<0x29, "and">  { let MHigh = 1; let mayLoad=0; let mayStore=0; let DecoderNamespace = "W65816MHigh"; let isCodeGenOnly = 1; }
def AND_Imm16 : InstImm16<0x29, "and"> { let MLow  = 1; let mayLoad=0; let mayStore=0; }
def AND_DP    : InstDP<0x25, "and">    { let mayStore = 0; }
def AND_Abs   : InstAbs<0x2D, "and">   { let mayStore = 0; }

def ORA_Imm8  : InstImm8<0x09, "ora">  { let MHigh = 1; let mayLoad=0; let mayStore=0; let DecoderNamespace = "W65816MHigh"; let isCodeGenOnly = 1; }
def ORA_Imm16 : InstImm16<0x09, "ora"> { let MLow  = 1; let mayLoad=0; let mayStore=0; }
def ORA_DP    : InstDP<0x05, "ora">    { let mayStore = 0; }
def ORA_Abs   : InstAbs<0x0D, "ora">   { let mayStore = 0; }

def EOR_Imm8  : InstImm8<0x49, "eor">  { let MHigh = 1; let mayLoad=0; let mayStore=0; let DecoderNamespace = "W65816MHigh"; let isCodeGenOnly = 1; }
def EOR_Imm16 : InstImm16<0x49, "eor"> { let MLow  = 1; let mayLoad=0; let mayStore=0; }
def EOR_DP    : InstDP<0x45, "eor">    { let mayStore = 0; }
def EOR_Abs   : InstAbs<0x4D, "eor">   { let mayStore = 0; }

def BIT_Imm8  : InstImm8<0x89, "bit">  { let MHigh = 1; let mayLoad=0; let mayStore=0; let DecoderNamespace = "W65816MHigh"; let isCodeGenOnly = 1; }
def BIT_Imm16 : InstImm16<0x89, "bit"> { let MLow  = 1; let mayLoad=0; let mayStore=0; }
def BIT_DP    : InstDP<0x24, "bit">    { let mayStore = 0; }
def BIT_Abs   : InstAbs<0x2C, "bit">   { let mayStore = 0; }

//---------------------------------------------------------------- INC/DEC
def INA : InstImplied<0x1A, "inc a">  { let mayLoad = 0; let mayStore = 0; }
def DEA : InstImplied<0x3A, "dec a">  { let mayLoad = 0; let mayStore = 0; }
def INX : InstImplied<0xE8, "inx">    { let mayLoad = 0; let mayStore = 0; }
def DEX : InstImplied<0xCA, "dex">    { let mayLoad = 0; let mayStore = 0; }
def INY : InstImplied<0xC8, "iny">    { let mayLoad = 0; let mayStore = 0; }
def DEY : InstImplied<0x88, "dey">    { let mayLoad = 0; let mayStore = 0; }

def INC_DP  : InstDP<0xE6, "inc">;
def INC_Abs : InstAbs<0xEE, "inc">;
def INC_DPX : InstDPX<0xF6, "inc">;
def INC_AbsX: InstAbsX<0xFE, "inc">;

def DEC_DP  : InstDP<0xC6, "dec">;
def DEC_Abs : InstAbs<0xCE, "dec">;
def DEC_DPX : InstDPX<0xD6, "dec">;
def DEC_AbsX: InstAbsX<0xDE, "dec">;

//---------------------------------------------------------------- Shifts
def ASL_A   : InstImplied<0x0A, "asl a">   { let mayLoad = 0; let mayStore = 0; }
def LSR_A   : InstImplied<0x4A, "lsr a">   { let mayLoad = 0; let mayStore = 0; }
def ROL_A   : InstImplied<0x2A, "rol a">   { let mayLoad = 0; let mayStore = 0; }
def ROR_A   : InstImplied<0x6A, "ror a">   { let mayLoad = 0; let mayStore = 0; }
def ASL_DP  : InstDP<0x06, "asl">;
def ASL_Abs : InstAbs<0x0E, "asl">;
def LSR_DP  : InstDP<0x46, "lsr">;
def LSR_Abs : InstAbs<0x4E, "lsr">;
def ROL_DP  : InstDP<0x26, "rol">;
def ROL_Abs : InstAbs<0x2E, "rol">;
def ROR_DP  : InstDP<0x66, "ror">;
def ROR_Abs : InstAbs<0x6E, "ror">;

//---------------------------------------------------------------- Transfers
def TAX : InstImplied<0xAA, "tax"> { let mayLoad = 0; let mayStore = 0; }
def TAY : InstImplied<0xA8, "tay"> { let mayLoad = 0; let mayStore = 0; }
def TXA : InstImplied<0x8A, "txa"> { let mayLoad = 0; let mayStore = 0; }
def TYA : InstImplied<0x98, "tya"> { let mayLoad = 0; let mayStore = 0; }
def TXY : InstImplied<0x9B, "txy"> { let mayLoad = 0; let mayStore = 0; }
def TYX : InstImplied<0xBB, "tyx"> { let mayLoad = 0; let mayStore = 0; }
def TXS : InstImplied<0x9A, "txs"> { let mayLoad = 0; let mayStore = 0; }
def TSX : InstImplied<0xBA, "tsx"> { let mayLoad = 0; let mayStore = 0; }
def TCD : InstImplied<0x5B, "tcd"> { let mayLoad = 0; let mayStore = 0; }
def TDC : InstImplied<0x7B, "tdc"> { let mayLoad = 0; let mayStore = 0; }
def TCS : InstImplied<0x1B, "tcs"> { let mayLoad = 0; let mayStore = 0; }
def TSC : InstImplied<0x3B, "tsc"> { let mayLoad = 0; let mayStore = 0; }

//---------------------------------------------------------------- Stack push/pull
def PHA : InstImplied<0x48, "pha">;
def PLA : InstImplied<0x68, "pla">;
def PHX : InstImplied<0xDA, "phx">;
def PLX : InstImplied<0xFA, "plx">;
def PHY : InstImplied<0x5A, "phy">;
def PLY : InstImplied<0x7A, "ply">;
def PHP : InstImplied<0x08, "php">;
def PLP : InstImplied<0x28, "plp">;
def PHB : InstImplied<0x8B, "phb">;
def PLB : InstImplied<0xAB, "plb">;
def PHD : InstImplied<0x0B, "phd">;
def PLD : InstImplied<0x2B, "pld">;
def PHK : InstImplied<0x4B, "phk">;
def PEA : InstAbs<0xF4, "pea">;
def PER : InstPCRel16<0x62, "per">;

//---------------------------------------------------------------- Branches
let isBranch = 1, isTerminator = 1, mayLoad = 0, mayStore = 0 in {
def BEQ : InstPCRel8<0xF0, "beq">;
def BNE : InstPCRel8<0xD0, "bne">;
def BCS : InstPCRel8<0xB0, "bcs">;
def BCC : InstPCRel8<0x90, "bcc">;
def BMI : InstPCRel8<0x30, "bmi">;
def BPL : InstPCRel8<0x10, "bpl">;
def BVS : InstPCRel8<0x70, "bvs">;
def BVC : InstPCRel8<0x50, "bvc">;
}

let isBranch = 1, isTerminator = 1, isBarrier = 1, mayLoad = 0, mayStore = 0 in {
def BRA : InstPCRel8<0x80, "bra">;
def BRL : InstPCRel16<0x82, "brl">;
def JMP_Abs  : InstAbs<0x4C, "jmp">;
def JML_Long : InstAbsLong<0x5C, "jml">;
}

//---------------------------------------------------------------- Calls
let isCall = 1, mayLoad = 0, mayStore = 0 in {
def JSR_Abs  : InstAbs<0x20, "jsr">;
def JSL_Long : InstAbsLong<0x22, "jsl">;
}

//---------------------------------------------------------------- Returns
let isReturn = 1, isTerminator = 1, isBarrier = 1, mayLoad = 0, mayStore = 0 in {
def RTS : InstImplied<0x60, "rts">;
def RTI : InstImplied<0x40, "rti">;
// RTL is the 65816 long return; we select it for the generic retglue node.
def RTL : InstImplied<0x6B, "rtl"> {
  let Pattern = [(W65816retglue)];
}
}

//---------------------------------------------------------------- Block move
// MVN/MVP are 3 bytes: opcode + destBank + srcBank.  WDC writes the
// operand order as "dst, src" but the bytes on the wire are dst-then-src.
// Block-move operands are bank bytes written without a '#' prefix
// (e.g. `mvn $01, $02`), so the parser produces AddrDP-kind operands,
// not immediates.  Use addrDP here to match that; the encoder path is
// identical since both are single-byte values.
class InstBlockMove<bits<8> op, string mnem>
    : W65816Inst<(outs), (ins addrDP:$dst, addrDP:$src),
                 !strconcat(mnem, "\t$dst, $src")> {
  let Size = 3;
  bits<8>  dst;
  bits<8>  src;
  bits<24> Inst;
  let Inst{7-0}   = op;
  let Inst{15-8}  = dst;
  let Inst{23-16} = src;
}

def MVN : InstBlockMove<0x54, "mvn">;
def MVP : InstBlockMove<0x44, "mvp">;

//---------------------------------------------------------------- Stack-rel
def LDA_StackRel : InstStackRel<0xA3, "lda">;
def STA_StackRel : InstStackRel<0x83, "sta">;
def ADC_StackRel : InstStackRel<0x63, "adc">;
def SBC_StackRel : InstStackRel<0xE3, "sbc">;
def CMP_StackRel : InstStackRel<0xC3, "cmp">;
def AND_StackRel : InstStackRel<0x23, "and">;
def ORA_StackRel : InstStackRel<0x03, "ora">;
def EOR_StackRel : InstStackRel<0x43, "eor">;

//===----------------------------------------------------------------------===//
// Branch patterns (placed after the Bxx defs).
//
// W65816brcc takes (Dest, CondCode) plus a glue from W65816cmp.  The CC
// constant maps to one of the eight Bxx instructions.  Values mirror
// W65816CC::CondCode in W65816.h.
//===----------------------------------------------------------------------===//

def : Pat<(W65816brcc bb:$dest, (i8 0)), (BEQ bb:$dest)>;
def : Pat<(W65816brcc bb:$dest, (i8 1)), (BNE bb:$dest)>;
def : Pat<(W65816brcc bb:$dest, (i8 2)), (BCS bb:$dest)>;
def : Pat<(W65816brcc bb:$dest, (i8 3)), (BCC bb:$dest)>;
def : Pat<(W65816brcc bb:$dest, (i8 4)), (BMI bb:$dest)>;
def : Pat<(W65816brcc bb:$dest, (i8 5)), (BPL bb:$dest)>;
def : Pat<(W65816brcc bb:$dest, (i8 6)), (BVS bb:$dest)>;
def : Pat<(W65816brcc bb:$dest, (i8 7)), (BVC bb:$dest)>;

// Unconditional branch from generic ISD::BR.
def : Pat<(br bb:$dest), (BRA bb:$dest)>;

// Memory inc/dec: `*p = *p + 1` → `INC abs`.  Single-instruction RMW
// instead of LDA → CLC → ADC #1 → STA.
def : Pat<(store
           (i16 (add (i16 (load (W65816Wrapper tglobaladdr:$g))),
                     (i16 1))),
           (W65816Wrapper tglobaladdr:$g)),
          (INC_Abs tglobaladdr:$g)>;
def : Pat<(store
           (i16 (add (i16 (load (W65816Wrapper tglobaladdr:$g))),
                     (i16 -1))),
           (W65816Wrapper tglobaladdr:$g)),
          (DEC_Abs tglobaladdr:$g)>;

// Direct call to a global / external symbol.  We use JSL (24-bit
// long jump-and-link) and RTL pairing throughout — matches the
// IIgs convention where main is entered via JSL, and means a
// function doesn't have to know how it was called to choose its
// return instruction.  A pseudo bridges the i16 symbol operand
// to JSL_Long's 24-bit operand class.
let isCall = 1, hasSideEffects = 0, mayLoad = 0, mayStore = 0,
    Defs = [A] in {
def JSLpseudo : W65816Pseudo<(outs), (ins i16imm:$dst),
                             "# JSLpseudo $dst", []>;
}
def : Pat<(W65816call (i16 tglobaladdr:$dst)),  (JSLpseudo tglobaladdr:$dst)>;
def : Pat<(W65816call (i16 texternalsym:$dst)), (JSLpseudo texternalsym:$dst)>;
