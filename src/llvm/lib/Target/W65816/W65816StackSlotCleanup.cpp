//===-- W65816StackSlotCleanup.cpp - Remove redundant spill/reload pairs --===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Post-RA cleanup that erases redundant STAfi+LDAfi pairs to the same
// stack slot when no instruction in between writes A or that slot.
//
// The greedy register allocator routinely emits this pattern when
// materialising a COPY of $a into a vreg that gets allocated back to
// $a — the spill+reload cycle is a no-op since A already holds the
// stored value.  The standard MachineLateInstrsCleanup pass only
// detects identical instructions; it doesn't recognise that
// `LDAfi slot` after `STAfi $a, slot` is a no-op.  We do the
// simple per-block scan here.
//
// Conservative: only matches adjacent STAfi+LDAfi pairs (no scan for
// instructions in between).  In practice the greedy-allocator-emitted
// pattern is always adjacent or near-adjacent, and the scheduler keeps
// it that way because the LDAfi feeds the next instruction.  If
// future codegen breaks this assumption, generalise to a longer scan
// with explicit clobber tracking.
//
//===----------------------------------------------------------------------===//

#include "W65816.h"
#include "W65816InstrInfo.h"
#include "W65816Subtarget.h"
#include "llvm/ADT/BitVector.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstr.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/TargetRegisterInfo.h"

using namespace llvm;

#define DEBUG_TYPE "w65816-stack-slot-cleanup"

namespace {

class W65816StackSlotCleanup : public MachineFunctionPass {
public:
  static char ID;

  W65816StackSlotCleanup() : MachineFunctionPass(ID) {}

  StringRef getPassName() const override {
    return "W65816 redundant stack-slot spill/reload elimination";
  }

  bool runOnMachineFunction(MachineFunction &MF) override;
};

} // namespace

char W65816StackSlotCleanup::ID = 0;

INITIALIZE_PASS(W65816StackSlotCleanup, DEBUG_TYPE,
                "W65816 redundant stack-slot spill/reload elimination",
                false, false)

FunctionPass *llvm::createW65816StackSlotCleanup() {
  return new W65816StackSlotCleanup();
}

// Returns true if MI references frame index FI as one of its operands.
// Used to bail dead-store removal when an intervening instruction
// reads or writes the slot.
static bool referencesFrameIndex(const MachineInstr &MI, int FI) {
  for (const MachineOperand &MO : MI.operands())
    if (MO.isFI() && MO.getIndex() == FI)
      return true;
  return false;
}

// Match `STAfi reg1, FI, 0; ... ; STAfi reg2, FI, 0` (kill via overwrite)
// or `STAfi reg, FI, 0; ... ; <return> (no read in between)` (dead store
// at function exit).  Both mean the first STAfi is dead.  Conservative:
// bails on anything that references the slot, calls, inline asm.  The
// slot must be a *local* (non-fixed) FrameIndex — args live across the
// function so we can't kill stores to fixed slots.
static bool tryEliminateDeadStore(MachineBasicBlock &MBB,
                                  MachineInstr &StaMI) {
  if (StaMI.getOpcode() != W65816::STAfi)
    return false;
  if (StaMI.getNumOperands() < 3 ||
      !StaMI.getOperand(1).isFI() ||
      !StaMI.getOperand(2).isImm() || StaMI.getOperand(2).getImm() != 0)
    return false;
  int StoredFI = StaMI.getOperand(1).getIndex();

  // Don't try to kill a store to a fixed (arg) slot — those are
  // observable to the caller.  Locals/spills are fair game.
  const MachineFunction *MF = StaMI.getMF();
  if (MF->getFrameInfo().isFixedObjectIndex(StoredFI))
    return false;

  auto It = std::next(StaMI.getIterator());
  while (It != MBB.end()) {
    MachineInstr &MI = *It;
    if (MI.isDebugInstr()) {
      ++It;
      continue;
    }
    // A subsequent STAfi to the same slot, offset 0, kills our store.
    if (MI.getOpcode() == W65816::STAfi &&
        MI.getNumOperands() >= 3 &&
        MI.getOperand(1).isFI() &&
        MI.getOperand(1).getIndex() == StoredFI &&
        MI.getOperand(2).isImm() && MI.getOperand(2).getImm() == 0) {
      // Found the killing store.  Erase the first.
      StaMI.eraseFromParent();
      return true;
    }
    // A return that doesn't read the slot kills the store too — the
    // local goes out of scope at function exit.
    if (MI.isReturn() && !referencesFrameIndex(MI, StoredFI)) {
      StaMI.eraseFromParent();
      return true;
    }
    // Anything else that touches the slot (load, ADC d,S, etc.) means
    // the first store IS observed — bail.
    if (referencesFrameIndex(MI, StoredFI))
      return false;
    // Inline asm / branches: too tricky.  Calls are OK to walk past —
    // local (non-fixed) slots are addressed at offsets the callee
    // can't reach (callee's S has been shifted down by JSL's
    // 3-byte return frame and any of its own pha/tsc adjustments,
    // so its `(4,s)` reads land above our locals).  We've already
    // bailed on fixed slots above, so reaching here means the slot
    // is local and call-safe.
    if (MI.isInlineAsm() || MI.isBranch())
      return false;
    ++It;
  }
  // Walked off the end of the BB without seeing a return/use.  Bail
  // (could fall through to a successor that reads the slot).
  return false;
}

// Match `STAfi reg, FI, 0; ... ; LDAfi destReg, FI, 0` when reg == destReg
// and nothing in between clobbers reg or the slot.  Erase the LDAfi.
static bool tryEliminateLoadAfterStore(MachineBasicBlock &MBB,
                                       MachineInstr &StaMI,
                                       const TargetRegisterInfo *TRI) {
  if (StaMI.getOpcode() != W65816::STAfi)
    return false;
  if (StaMI.getNumOperands() < 3 ||
      !StaMI.getOperand(0).isReg() ||
      !StaMI.getOperand(1).isFI() ||
      !StaMI.getOperand(2).isImm() || StaMI.getOperand(2).getImm() != 0)
    return false;
  Register StoredReg = StaMI.getOperand(0).getReg();
  int StoredFI = StaMI.getOperand(1).getIndex();

  // Walk forward looking for the matching LDAfi.  Bail on any
  // instruction that could clobber StoredReg or write the slot.
  auto It = std::next(StaMI.getIterator());
  while (It != MBB.end()) {
    MachineInstr &MI = *It;
    if (MI.isDebugInstr()) {
      ++It;
      continue;
    }
    if (MI.getOpcode() == W65816::LDAfi &&
        MI.getNumOperands() >= 3 &&
        MI.getOperand(1).isFI() &&
        MI.getOperand(1).getIndex() == StoredFI &&
        MI.getOperand(2).isImm() && MI.getOperand(2).getImm() == 0 &&
        MI.getOperand(0).isReg() &&
        MI.getOperand(0).getReg() == StoredReg) {
      MI.eraseFromParent();
      return true;
    }
    // Calls clobber A — be safe.
    if (MI.isCall())
      return false;
    // Any other instruction that defines StoredReg or stores to the
    // slot invalidates the redundancy — bail.
    if (MI.modifiesRegister(StoredReg, TRI))
      return false;
    if (MI.getOpcode() == W65816::STAfi &&
        MI.getNumOperands() >= 2 && MI.getOperand(1).isFI() &&
        MI.getOperand(1).getIndex() == StoredFI)
      return false;
    ++It;
  }
  return false;
}

bool W65816StackSlotCleanup::runOnMachineFunction(MachineFunction &MF) {
  const TargetRegisterInfo *TRI = MF.getSubtarget().getRegisterInfo();
  bool Changed = false;

  // Pass 0: rewrite `LDAi16imm $a, imm` immediately followed by
  // `COPY $x = $a` (with no intervening A clobber) into
  // `LDXi16imm $x, imm`.  Run BEFORE the spill/reload cleanups so
  // the disappearing A clobber unblocks subsequent STAfi+LDAfi
  // pair removal.
  for (MachineBasicBlock &MBB : MF) {
    SmallVector<MachineInstr *, 4> Worklist;
    for (MachineInstr &MI : MBB)
      if (MI.getOpcode() == W65816::LDAi16imm)
        Worklist.push_back(&MI);
    for (MachineInstr *Lda : Worklist) {
      if (Lda->getNumOperands() < 2 || !Lda->getOperand(0).isReg() ||
          Lda->getOperand(0).getReg() != W65816::A)
        continue;
      auto It = std::next(Lda->getIterator());
      while (It != MBB.end() && It->isDebugInstr())
        ++It;
      if (It == MBB.end())
        continue;
      MachineInstr &Next = *It;
      if (!Next.isCopy())
        continue;
      Register DstReg = Next.getOperand(0).getReg();
      Register SrcReg = Next.getOperand(1).getReg();
      if (DstReg != W65816::X || SrcReg != W65816::A)
        continue;
      const MachineOperand &ImmMO = Lda->getOperand(1);
      const TargetInstrInfo *TII = MF.getSubtarget().getInstrInfo();
      MachineInstrBuilder Mib =
          BuildMI(MBB, Lda->getIterator(), Lda->getDebugLoc(),
                  TII->get(W65816::LDXi16imm), W65816::X);
      if (ImmMO.isImm())
        Mib.addImm(ImmMO.getImm());
      else
        Mib.add(ImmMO);
      Lda->eraseFromParent();
      Next.eraseFromParent();
      Changed = true;
    }
  }

  // Pass 1: redundant LDAfi after STAfi (load-after-same-store with
  // matching register).  Two-pass over Stores worklist to avoid
  // iterator invalidation when we erase the LDAfi mid-walk.
  for (MachineBasicBlock &MBB : MF) {
    SmallVector<MachineInstr *, 8> Stores;
    for (MachineInstr &MI : MBB)
      if (MI.getOpcode() == W65816::STAfi)
        Stores.push_back(&MI);
    for (MachineInstr *StaMI : Stores)
      if (tryEliminateLoadAfterStore(MBB, *StaMI, TRI))
        Changed = true;
  }

  // Pass 2: dead stores (STAfi to slot followed by another STAfi to
  // the same slot with no intervening read).  This catches the
  // arg0_lo "preserve" spill that the regalloc emits even though the
  // value is consumed by the very next instruction.
  for (MachineBasicBlock &MBB : MF) {
    SmallVector<MachineInstr *, 8> Stores;
    for (MachineInstr &MI : MBB)
      if (MI.getOpcode() == W65816::STAfi)
        Stores.push_back(&MI);
    for (MachineInstr *StaMI : Stores)
      if (tryEliminateDeadStore(MBB, *StaMI))
        Changed = true;
  }

  // Pass 2.5: deleted (logic moved to Pass 0 above).
  // `COPY $x = $a` (with no intervening A use/def) into
  // `LDXi16imm $x, imm`, removing the A clobber.  Without this, the
  // regalloc materialises i16 constants via Acc16 (LDAi16imm) even
  // when the only consumer is CopyToReg($x), forcing a TAX round-trip
  // and (often) a spill+reload of A's previous value.  Common case:
  // the high half of `(zext i16 to i32)` returns, where hi = 0.
  for (MachineBasicBlock &MBB : MF) {
    SmallVector<MachineInstr *, 4> Worklist;
    for (MachineInstr &MI : MBB)
      if (MI.getOpcode() == W65816::LDAi16imm)
        Worklist.push_back(&MI);
    for (MachineInstr *Lda : Worklist) {
      // The LDA's def must be $a (post-RA) and the next instruction
      // must be a COPY $x = $a.
      if (Lda->getNumOperands() < 2 || !Lda->getOperand(0).isReg() ||
          Lda->getOperand(0).getReg() != W65816::A)
        continue;
      auto It = std::next(Lda->getIterator());
      // Skip debug instructions.
      while (It != MBB.end() && It->isDebugInstr())
        ++It;
      if (It == MBB.end())
        continue;
      MachineInstr &Next = *It;
      if (!Next.isCopy())
        continue;
      Register DstReg = Next.getOperand(0).getReg();
      Register SrcReg = Next.getOperand(1).getReg();
      if (DstReg != W65816::X || SrcReg != W65816::A)
        continue;
      // Replace LDAi16imm with LDXi16imm and erase the COPY.
      const MachineOperand &ImmMO = Lda->getOperand(1);
      const TargetInstrInfo *TII = MF.getSubtarget().getInstrInfo();
      MachineInstrBuilder Mib =
          BuildMI(MBB, Lda->getIterator(), Lda->getDebugLoc(),
                  TII->get(W65816::LDXi16imm), W65816::X);
      if (ImmMO.isImm())
        Mib.addImm(ImmMO.getImm());
      else
        Mib.add(ImmMO);
      Lda->eraseFromParent();
      Next.eraseFromParent();
      Changed = true;
    }
  }

  // Pass 3: zero-size unused local frame objects so the
  // PrologueEpilogue pass shrinks the prologue PHAs / TSC reservation.
  // Walk the MIR collecting which FIs are still referenced; any
  // *non-fixed* (local) FI with no remaining reference is dead.  We
  // can't safely remove it (RemoveStackObject can shift indexes); we
  // just zero-size it via setObjectSize, which is enough for the
  // frame layout pass to skip it.
  MachineFrameInfo &MFI = MF.getFrameInfo();
  if (MFI.getNumObjects() > 0) {
    BitVector Used(MFI.getObjectIndexEnd() - MFI.getObjectIndexBegin());
    auto Mark = [&](int FI) {
      int Idx = FI - MFI.getObjectIndexBegin();
      if (Idx >= 0 && Idx < (int)Used.size())
        Used.set(Idx);
    };
    for (MachineBasicBlock &MBB : MF)
      for (MachineInstr &MI : MBB)
        for (MachineOperand &MO : MI.operands())
          if (MO.isFI())
            Mark(MO.getIndex());
    for (int FI = MFI.getObjectIndexBegin();
         FI < MFI.getObjectIndexEnd(); ++FI) {
      // Skip fixed (arg) slots — those are "owned" by the caller.
      if (MFI.isFixedObjectIndex(FI))
        continue;
      int Idx = FI - MFI.getObjectIndexBegin();
      if (Idx < 0 || Idx >= (int)Used.size() || Used.test(Idx))
        continue;
      // Already zero-sized?  Skip.
      if (MFI.getObjectSize(FI) == 0)
        continue;
      // Don't touch dead-stripped objects either.
      if (MFI.isDeadObjectIndex(FI))
        continue;
      MFI.setObjectSize(FI, 0);
      Changed = true;
    }
  }

  return Changed;
}
