//==-- W65816.h - Top-level interface for W65816 representation --*- C++ -*-==//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file contains the entry points for global functions defined in the
// LLVM W65816 backend.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_TARGET_W65816_W65816_H
#define LLVM_LIB_TARGET_W65816_W65816_H

#include "MCTargetDesc/W65816MCTargetDesc.h"
#include "llvm/Target/TargetMachine.h"

namespace W65816CC {
// 65816 branch condition codes.  Encoded as i8 immediate operands in
// the BR_CC SDNode and tablegen patterns.
//
// 0..7 map to single Bxx instructions.  8..11 are pseudo codes that
// expand to a two-branch sequence — needed for SETGT/SETLE/SETUGT/
// SETULE when the operand we'd swap to LHS is a load (no
// pattern-match for load on LHS without spilling A).  Only used in
// SELECT_CC16's custom inserter; never reaches a single Bxx.
enum CondCode {
  COND_EQ = 0,  // BEQ
  COND_NE = 1,  // BNE
  COND_HS = 2,  // BCS  (unsigned >=)
  COND_LO = 3,  // BCC  (unsigned <)
  COND_MI = 4,  // BMI  (negative,  signed <)
  COND_PL = 5,  // BPL  (non-negative, signed >=)
  COND_VS = 6,  // BVS  (overflow)
  COND_VC = 7,  // BVC  (no overflow)
  // Multi-branch pseudo codes (handled by SELECT_CC16 inserter):
  COND_GT_MB = 8,  // signed >   : take if (PL && NE)
  COND_LE_MB = 9,  // signed <=  : take if (MI || EQ)
  COND_HI_MB = 10, // unsigned > : take if (HS && NE)
  COND_LS_MB = 11, // unsigned <=: take if (LO || EQ)
  COND_INVALID = -1
};
} // namespace W65816CC

namespace llvm {

class FunctionPass;
class W65816TargetMachine;
class PassRegistry;

FunctionPass *createW65816ISelDag(W65816TargetMachine &TM,
                                  CodeGenOptLevel OptLevel);

// Post-RA cleanup: removes redundant STAfi+LDAfi same-slot pairs that
// the greedy allocator emits when materialising a COPY $a -> vreg as
// a spill/reload cycle, even though A still holds the value.  See
// W65816StackSlotCleanup.cpp.
FunctionPass *createW65816StackSlotCleanup();

void initializeW65816AsmPrinterPass(PassRegistry &);
void initializeW65816DAGToDAGISelLegacyPass(PassRegistry &);
void initializeW65816StackSlotCleanupPass(PassRegistry &);

} // namespace llvm

#endif
