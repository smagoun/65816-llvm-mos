//===-- W65816FrameLowering.cpp - W65816 Frame Information ----------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Skeleton frame lowering.  The 65816 stack grows downward and has a 1-byte
// alignment; prologue and epilogue emission will be implemented alongside
// the full calling convention.
//
//===----------------------------------------------------------------------===//

#include "W65816FrameLowering.h"
#include "W65816InstrInfo.h"
#include "W65816MachineFunctionInfo.h"
#include "W65816Subtarget.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/IR/Function.h"
#include "llvm/Support/ErrorHandling.h"

using namespace llvm;

// (The pure-i8-detection helpers were removed when the prologue went
// to "always 16-bit M".  See emitPrologue comment.)

W65816FrameLowering::W65816FrameLowering(const W65816Subtarget &STI)
    : TargetFrameLowering(TargetFrameLowering::StackGrowsDown, Align(1), 0,
                          Align(1)) {}

bool W65816FrameLowering::hasFPImpl(const MachineFunction &MF) const {
  // The 65816 has no native frame pointer — direct page would be the
  // logical home for one but we don't reserve it.  Return false so
  // every function uses pure stack-relative addressing for locals.
  // Variable-size objects (alloca with non-constant size) and
  // frameaddress() intrinsics will need a real FP eventually.
  return false;
}

bool W65816FrameLowering::hasReservedCallFrame(const MachineFunction &MF) const {
  // Returning false is required for correctness: LowerCall pushes
  // outgoing args via PUSH16 (PHA), which incrementally shifts SP
  // between ADJCALLSTACKDOWN and ADJCALLSTACKUP.  With a reserved
  // call frame, PEI assumes SP is stable across calls and bakes
  // FrameOffset+StackSize into LDA_StackRel.  Then any FI access
  // that the scheduler interleaves with pushed args (e.g. loading
  // a *later* arg from the caller's frame to push it) reads from
  // the wrong offset — silently miscompiling 2+ arg libcalls.
  // hasReservedCallFrame=false makes PEI add the DOWN-amount to
  // FI offsets between ADJCALLSTACKDOWN and ADJCALLSTACKUP,
  // recovering correctness.
  return false;
}

void W65816FrameLowering::emitPrologue(MachineFunction &MF,
                                       MachineBasicBlock &MBB) const {
  // Pick canonical mode based on whether the function uses any 8-bit
  // accumulator values.  Pure-i16 functions get REP #$30 (16-bit M+X);
  // any-i8 functions get REP #$10 + SEP #$20 (16-bit X, 8-bit A).
  // This is a coarse heuristic until the REP/SEP scheduling pass
  // (design doc §3.3) can insert mode transitions per-region.
  const W65816Subtarget &STI = MF.getSubtarget<W65816Subtarget>();
  const W65816InstrInfo &TII = *STI.getInstrInfo();
  const MachineRegisterInfo &MRI = MF.getRegInfo();
  MachineBasicBlock::iterator MBBI = MBB.begin();
  DebugLoc DL;

  // Always enter in 16-bit M+X (REP #$30).  Per-instruction i8 ops wrap
  // themselves with SEP #$20 / REP #$20 in their AsmPrinter expansion;
  // W65816SepRepCleanup coalesces adjacent toggles so back-to-back i8
  // ops collapse into a single SEP/REP region (recovering the byte-
  // heavy "pure-i8" prologue's efficiency without its hazards).
  //
  // The earlier "pure-i8" heuristic (REP #$10 + SEP #$20 prologue) was
  // a silent miscompile: late-stage i8→i16 sign extension and any other
  // i16 op the back-end emits *without* a wrap — `and #$ff`, `eor #$80`,
  // `adc #$ff80`, etc. — would assemble as 3-byte i16 immediates but
  // execute in M=1 where the CPU only reads the low byte.  The next
  // immediate byte then becomes the next opcode (often $00 = BRK).
  // Caught by tracing inc_g for `char inc_g(void) { g++; return g; }`.
  (void)MRI;
  MF.getInfo<W65816MachineFunctionInfo>()->setUsesAcc8(false);
  BuildMI(MBB, MBBI, DL, TII.get(W65816::REP)).addImm(0x30);

  // Reserve stack space for locals/spills.
  //
  // Critical: arg0 lives in A on entry, so the prologue MUST NOT
  // clobber A.  The naive `TSC; SEC; SBC #N; TCS` sequence destroys A
  // (TSC overwrites A with SP) — used to silently corrupt arg0 in
  // every function with a stack frame, until this fix.
  //
  // Strategy (16-bit M):
  //   - Small frames (N <= 14 bytes): use N/2 `PHA` instructions.  PHA
  //     pushes A's value (whatever it is — including arg0) and only
  //     decrements S.  A is not modified.  N/2 bytes of code per call.
  //     Side-effect: the bytes pushed contain copies of arg0; the body's
  //     regalloc-inserted spills may overwrite them, which is fine.
  //   - Larger frames: TAY/TSC/.../TYA — 8 bytes total, preserves A
  //     through Y as a temporary.  Y is caller-saved by our (loose) ABI.
  //
  // Strategy (8-bit M): PHA in 8-bit M pushes 1 byte, so N PHAs for
  // N bytes.  Without this, spills land on top of the return address
  // and corrupt it (was a latent silent crash for 8-bit M functions
  // that needed any spilling).
  uint64_t StackSize = MF.getFrameInfo().getStackSize();
  bool HasVLA = MF.getFrameInfo().hasVarSizedObjects();

  // For VLA functions, save entry SP to DP $F4..$F5 BEFORE any frame
  // allocation so the epilogue can restore it directly (undoing both
  // the static frame and any dynamic_stackalloc bytes).  $F4 is the
  // saved-SP slot; $F0..$F1 is reserved for i64 return high-half;
  // $E0..$EF is libcall scratch.  TAY around the TSC preserves A
  // (which holds arg0).
  if (HasVLA) {
    BuildMI(MBB, MBBI, DL, TII.get(W65816::TAY));    // save A
    BuildMI(MBB, MBBI, DL, TII.get(W65816::TSC));    // A = SP
    BuildMI(MBB, MBBI, DL, TII.get(W65816::STA_DP)).addImm(0xF4);
    BuildMI(MBB, MBBI, DL, TII.get(W65816::TYA));    // restore A
  }

  if (StackSize > 0) {
    // Cycle math: each PHA is 4 cyc; the TSC-sequence (TAY+TSC+SEC+
    // SBC+TCS+TYA) is 13 cyc total.  N PHAs win on cycles when 4*N <= 13,
    // i.e. up to 3 PHAs (6-byte frame).  At N=4 (8 bytes): 16 cyc PHAs vs
    // 13 cyc TSC-seq → TSC wins.  Threshold at 6 bytes for speed.
    // (Bytes: N PHAs cost N bytes; TSC-seq costs 8 bytes.  We're
    // optimizing for speed per the project directive.)
    if (StackSize <= 6 && (StackSize % 2) == 0) {
      // Small frame: N/2 PHAs.  Preserves A.
      for (uint64_t i = 0; i < StackSize / 2; ++i)
        BuildMI(MBB, MBBI, DL, TII.get(W65816::PHA));
    } else {
      // Larger frame: TAY/TSC/.../TYA bracket.  Preserves A via Y as a
      // temp.
      BuildMI(MBB, MBBI, DL, TII.get(W65816::TAY));
      BuildMI(MBB, MBBI, DL, TII.get(W65816::TSC));
      BuildMI(MBB, MBBI, DL, TII.get(W65816::SEC));
      BuildMI(MBB, MBBI, DL, TII.get(W65816::SBC_Imm16))
          .addImm(StackSize);
      BuildMI(MBB, MBBI, DL, TII.get(W65816::TCS));
      BuildMI(MBB, MBBI, DL, TII.get(W65816::TYA));
    }
  }
}

void W65816FrameLowering::emitEpilogue(MachineFunction &MF,
                                       MachineBasicBlock &MBB) const {
  // Mirror image of the prologue: release any reserved frame bytes
  // before the RTL.
  uint64_t StackSize = MF.getFrameInfo().getStackSize();
  bool HasVLA = MF.getFrameInfo().hasVarSizedObjects();
  if (StackSize == 0 && !HasVLA)
    return;

  const W65816Subtarget &STI = MF.getSubtarget<W65816Subtarget>();
  const W65816InstrInfo &TII = *STI.getInstrInfo();
  MachineBasicBlock::iterator MBBI = MBB.getLastNonDebugInstr();
  // Insert before the terminator (the return).
  DebugLoc DL = MBBI != MBB.end() ? MBBI->getDebugLoc() : DebugLoc();

  // VLA cleanup: restore entry SP from DP $F4 (saved in prologue).
  // This subsumes BOTH the static frame and any dynamic_stackalloc
  // bytes — we can skip the per-byte PLY/PLA loop entirely.  Preserve
  // A through TAY/TYA since it holds the return value.
  if (HasVLA) {
    BuildMI(MBB, MBBI, DL, TII.get(W65816::TAY));
    BuildMI(MBB, MBBI, DL, TII.get(W65816::LDA_DP)).addImm(0xF4);
    BuildMI(MBB, MBBI, DL, TII.get(W65816::TCS));
    BuildMI(MBB, MBBI, DL, TII.get(W65816::TYA));
    return;
  }

  // Prologue is always 16-bit M now (see emitPrologue).  No 8-bit
  // epilogue branch needed.

  // 16-bit M epilogue.  Mirror the prologue: A holds the return value
  // at this point and MUST be preserved.  Small frames release via
  // N/2 PLY (pop into Y, discard); larger frames use
  // TAY/TSC/CLC/ADC #N/TCS/TYA.
  // Mirror the prologue threshold (see comment there).
  if (StackSize <= 6 && (StackSize % 2) == 0) {
    for (uint64_t i = 0; i < StackSize / 2; ++i)
      BuildMI(MBB, MBBI, DL, TII.get(W65816::PLY));
    return;
  }
  BuildMI(MBB, MBBI, DL, TII.get(W65816::TAY));
  BuildMI(MBB, MBBI, DL, TII.get(W65816::TSC));
  BuildMI(MBB, MBBI, DL, TII.get(W65816::CLC));
  BuildMI(MBB, MBBI, DL, TII.get(W65816::ADC_Imm16))
      .addImm(StackSize);
  BuildMI(MBB, MBBI, DL, TII.get(W65816::TCS));
  BuildMI(MBB, MBBI, DL, TII.get(W65816::TYA));
}

MachineBasicBlock::iterator W65816FrameLowering::eliminateCallFramePseudoInstr(
    MachineFunction &MF, MachineBasicBlock &MBB,
    MachineBasicBlock::iterator I) const {
  const W65816Subtarget &STI = MF.getSubtarget<W65816Subtarget>();
  const W65816InstrInfo &TII = *STI.getInstrInfo();

  // ADJCALLSTACKDOWN does nothing — we push args via PUSH16/PHA which
  // implicitly decrements SP, so no separate adjustment is needed.
  // ADJCALLSTACKUP releases all the pushed bytes after a call.
  //
  // Critical: A holds the callee's return value here, so this MUST NOT
  // clobber A.  The naive `tsc;clc;adc #N;tcs` does (TSC overwrites A),
  // which silently corrupts every call's return value.  Same fix as the
  // epilogue: small N via PLY (clobbers Y, preserves A); larger N via
  // TAY/.../TYA bracket.
  if (I->getOpcode() == W65816::ADJCALLSTACKUP) {
    int N = I->getOperand(0).getImm();
    if (N > 0) {
      DebugLoc DL = I->getDebugLoc();
      if (N <= 14 && (N % 2) == 0) {
        for (int i = 0; i < N / 2; ++i)
          BuildMI(MBB, I, DL, TII.get(W65816::PLY));
      } else {
        BuildMI(MBB, I, DL, TII.get(W65816::TAY));
        BuildMI(MBB, I, DL, TII.get(W65816::TSC));
        BuildMI(MBB, I, DL, TII.get(W65816::CLC));
        BuildMI(MBB, I, DL, TII.get(W65816::ADC_Imm16)).addImm(N);
        BuildMI(MBB, I, DL, TII.get(W65816::TCS));
        BuildMI(MBB, I, DL, TII.get(W65816::TYA));
      }
    }
  }
  return MBB.erase(I);
}
