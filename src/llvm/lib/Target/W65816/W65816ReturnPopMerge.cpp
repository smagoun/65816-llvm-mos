//===-- W65816ReturnPopMerge.cpp - Merge stack releases into returns -----===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===---------------------------------------------------------------------===//
//
// Pre-emit: a path that ends in a return releases its stack in pieces.
// The last call's argument cleanup (N/2 PLY, or TSC/CLC/ADC/TCS) runs,
// then the epilogue's own frame release, often in a shared return block
// that branch folding tail-merged the two into, behind a BRA:
//
//     jsl  f                 jsl  f
//     ply                    tsc
//     ply          =>        clc
//     bra  .Lret             adc  #10
//   .Lret:                   tcs
//     ply                    rtl
//     ply
//     ply
//     rtl
//
// Here 25 cycles of pulls and 3 of branch become 9.  For every block whose
// path to a return is nothing but stack releases (in the block's tail,
// then through blocks made only of releases and reached by fall-through
// or an unconditional branch), add the bytes up and, when one release
// sized for the total is cheaper, give the block its own copy of it and
// of the return.  The release keeps what the return reads (A, X, Y by its
// implicit uses) and picks its form by W65816Helpers::emitStackRelease;
// flags are dead at a return.  Return blocks left without predecessors
// are deleted.
//
// Kill switch: W65816_DISABLE_RETURN_POP_MERGE=1.
//
//===---------------------------------------------------------------------===//

#include "W65816.h"
#include "W65816InstrInfo.h"
#include "W65816Subtarget.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"

using namespace llvm;

#define DEBUG_TYPE "w65816-return-pop-merge"

namespace {

class W65816ReturnPopMerge : public MachineFunctionPass {
public:
  static char ID;
  W65816ReturnPopMerge() : MachineFunctionPass(ID) {}
  bool runOnMachineFunction(MachineFunction &MF) override;
  StringRef getPassName() const override {
    return "W65816 merge stack releases into returns";
  }
};

char W65816ReturnPopMerge::ID = 0;

// What the return reads, which a merged release must keep.
struct KeepSet {
  bool A = true;
  bool X = true;
  bool Y = true;
};

// A run of stack releases ending at a block position.
struct ReleaseRun {
  MachineBasicBlock::iterator Begin;
  int64_t Bytes = 0;
  unsigned Cost = 0;
};

bool isImm(const MachineInstr &MI, unsigned Opc, int64_t Imm) {
  return MI.getOpcode() == Opc && MI.getOperand(0).isImm() &&
         MI.getOperand(0).getImm() == Imm;
}

// The TSC / CLC / ADC #k / TCS core ending at TCS (It), with its first
// instruction in Begin and k in Bytes.
bool matchAdcCore(MachineBasicBlock &MBB, MachineBasicBlock::iterator It,
                  MachineBasicBlock::iterator &Begin, int64_t &Bytes) {
  if (It->getOpcode() != W65816::TCS || It == MBB.begin())
    return false;
  MachineBasicBlock::iterator Adc = std::prev(It);
  if (Adc->getOpcode() != W65816::ADC_Imm16 || !Adc->getOperand(0).isImm() ||
      Adc == MBB.begin())
    return false;
  MachineBasicBlock::iterator Clc = std::prev(Adc);
  if (Clc->getOpcode() != W65816::CLC || Clc == MBB.begin())
    return false;
  MachineBasicBlock::iterator Tsc = std::prev(Clc);
  if (Tsc->getOpcode() != W65816::TSC)
    return false;
  Begin = Tsc;
  Bytes = Adc->getOperand(0).getImm();
  // A release, not an allocation written as a wrapping add.
  return Bytes > 0 && Bytes < 0x8000;
}

// Walk back from End over the stack releases emitStackRelease and the
// call cleanup produce: PLY / PLX (Y / X not kept), TSC/CLC/ADC/TCS,
// and that bracketed by TAY/TYA, TAX/TXA or STA $E0 / LDA $E0, costed
// by W65816Helpers::cycleByteCost as emitStackRelease's choices are.
ReleaseRun scanRunBack(MachineBasicBlock &MBB, MachineBasicBlock::iterator End,
                       const KeepSet &Keep) {
  ReleaseRun Run;
  Run.Begin = End;
  while (Run.Begin != MBB.begin()) {
    MachineBasicBlock::iterator It = std::prev(Run.Begin);
    unsigned Opc = It->getOpcode();
    if ((Opc == W65816::PLY && !Keep.Y) || (Opc == W65816::PLX && !Keep.X)) {
      Run.Begin = It;
      Run.Bytes += 2;
      Run.Cost += W65816Helpers::cycleByteCost(5, 1);
      continue;
    }
    MachineBasicBlock::iterator Begin;
    int64_t Bytes;
    if (matchAdcCore(MBB, It, Begin, Bytes)) {
      Run.Begin = Begin;
      Run.Bytes += Bytes;
      Run.Cost += W65816Helpers::cycleByteCost(9, 6);
      continue;
    }
    // The bracket's two instructions: 4 cycles and 2 bytes for the
    // transfers, 8 and 4 for the direct-page store and load.
    unsigned Open;
    unsigned Cycles;
    unsigned Size;
    if (Opc == W65816::TYA) {
      Open = W65816::TAY;
      Cycles = 9 + 4;
      Size = 6 + 2;
    } else if (Opc == W65816::TXA) {
      Open = W65816::TAX;
      Cycles = 9 + 4;
      Size = 6 + 2;
    } else if (isImm(*It, W65816::LDA_DP, 0xE0)) {
      Open = W65816::STA_DP;
      Cycles = 9 + 8;
      Size = 6 + 4;
    } else {
      break;
    }
    if (It == MBB.begin() || !matchAdcCore(MBB, std::prev(It), Begin, Bytes) ||
        Begin == MBB.begin())
      break;
    MachineBasicBlock::iterator O = std::prev(Begin);
    if (O->getOpcode() != Open ||
        (Open == W65816::STA_DP && !isImm(*O, W65816::STA_DP, 0xE0)))
      break;
    Run.Begin = O;
    Run.Bytes += Bytes;
    Run.Cost += W65816Helpers::cycleByteCost(Cycles, Size);
  }
  return Run;
}

// Whether M is 16-bit at the start of a run: the nearest SEP / REP above
// it in the block touching M is not a SEP (blocks start in 16-bit M).
bool sixteenBitMAt(MachineBasicBlock &MBB, MachineBasicBlock::iterator It) {
  while (It != MBB.begin()) {
    --It;
    unsigned Opc = It->getOpcode();
    if ((Opc == W65816::SEP || Opc == W65816::REP) &&
        It->getOperand(0).isImm() && (It->getOperand(0).getImm() & 0x20))
      return Opc == W65816::REP;
  }
  return true;
}

// Cost of reaching the next block: the unconditional branch's, or none
// for a fall-through.
unsigned branchCost(const MachineInstr *Br) {
  if (!Br)
    return 0;
  switch (Br->getOpcode()) {
  case W65816::BRL:
    return W65816Helpers::cycleByteCost(4, 3);
  case W65816::JMP_Abs:
    return W65816Helpers::cycleByteCost(3, 3);
  default:
    return W65816Helpers::cycleByteCost(3, 2);
  }
}

// The block's lone successor and the unconditional branch (or nullptr
// for a fall-through) that reaches it, when that is all its terminators
// do.  Null when the block returns, branches conditionally or has other
// successors.
MachineBasicBlock *loneSuccessor(MachineBasicBlock &MBB, MachineInstr *&Br) {
  Br = nullptr;
  if (MBB.succ_size() != 1)
    return nullptr;
  MachineBasicBlock *S = *MBB.succ_begin();
  MachineBasicBlock::iterator T = MBB.getFirstTerminator();
  if (T == MBB.end())
    return MBB.isLayoutSuccessor(S) ? S : nullptr;
  if (std::next(T) != MBB.end())
    return nullptr;
  unsigned Opc = T->getOpcode();
  if (Opc != W65816::BRA && Opc != W65816::BRL && Opc != W65816::JMP_Abs)
    return nullptr;
  if (!T->getOperand(0).isMBB() || T->getOperand(0).getMBB() != S)
    return nullptr;
  Br = &*T;
  return S;
}

KeepSet keepFor(const MachineInstr &Ret) {
  const TargetRegisterInfo *TRI =
      Ret.getMF()->getSubtarget().getRegisterInfo();
  KeepSet Keep;
  Keep.A = Ret.readsRegister(W65816::A, TRI);
  Keep.X = Ret.readsRegister(W65816::X, TRI);
  Keep.Y = Ret.readsRegister(W65816::Y, TRI);
  return Keep;
}

MachineInstr *returnOf(MachineBasicBlock &MBB) {
  MachineBasicBlock::iterator T = MBB.getFirstTerminator();
  if (T == MBB.end() || std::next(T) != MBB.end() ||
      T->getOpcode() != W65816::RTL)
    return nullptr;
  return &*T;
}

} // namespace

bool W65816ReturnPopMerge::runOnMachineFunction(MachineFunction &MF) {
  if (getenv("W65816_DISABLE_RETURN_POP_MERGE"))
    return false;
  const TargetInstrInfo &TII = *MF.getSubtarget().getInstrInfo();
  bool Changed = false;
  SmallVector<MachineBasicBlock *, 8> Orphans;

  for (MachineBasicBlock &MBB : MF) {
    // The release-only chain from MBB to a return, if any.
    MachineInstr *Ret = returnOf(MBB);
    SmallVector<MachineBasicBlock *, 4> Chain;
    SmallVector<MachineInstr *, 4> Branches;
    if (!Ret) {
      MachineBasicBlock *B = &MBB;
      while (!Ret && Chain.size() < 4) {
        MachineInstr *Br;
        MachineBasicBlock *S = loneSuccessor(*B, Br);
        if (!S || S == &MBB || S->isEHPad() || S->hasAddressTaken())
          break;
        Chain.push_back(S);
        Branches.push_back(Br);
        Ret = returnOf(*S);
        B = S;
      }
      if (!Ret)
        continue;
    }
    KeepSet Keep = keepFor(*Ret);
    int64_t Bytes = 0;
    unsigned OldCost = 0;
    bool Pure = true;
    for (unsigned I = 0; I < Chain.size(); ++I) {
      MachineBasicBlock *S = Chain[I];
      ReleaseRun Run = scanRunBack(*S, S->getFirstTerminator(), Keep);
      if (Run.Begin != S->begin()) {
        Pure = false;
        break;
      }
      Bytes += Run.Bytes;
      OldCost += Run.Cost + branchCost(Branches[I]);
    }
    if (!Pure)
      continue;
    MachineBasicBlock::iterator End = MBB.getFirstTerminator();
    ReleaseRun Own = scanRunBack(MBB, End, Keep);
    if (!sixteenBitMAt(MBB, Own.Begin))
      continue;
    Bytes += Own.Bytes;
    OldCost += Own.Cost;
    // A block of its own pays one byte for its copy of the return.
    unsigned NewCost = W65816Helpers::stackReleaseCost(Bytes, Keep.A, Keep.X,
                                                       Keep.Y) +
                       (Chain.empty() ? 0 : 1);
    if (NewCost >= OldCost)
      continue;
    // MBB's tail from the run on goes (its branch, or its own return),
    // replaced by the one release and a copy of the return.
    DebugLoc DL = Ret->getDebugLoc();
    MachineInstr *NewRet = MF.CloneMachineInstr(Ret);
    MBB.erase(Own.Begin, MBB.end());
    W65816Helpers::emitStackRelease(MBB, MBB.end(), DL, TII, Bytes, Keep.A,
                                    Keep.X, Keep.Y);
    MBB.insert(MBB.end(), NewRet);
    if (!Chain.empty()) {
      MBB.removeSuccessor(Chain.front());
      Orphans.push_back(Chain.front());
    }
    Changed = true;
  }

  // Delete the chain blocks nothing reaches any more.
  SmallPtrSet<MachineBasicBlock *, 8> Erased;
  while (!Orphans.empty()) {
    MachineBasicBlock *B = Orphans.pop_back_val();
    if (Erased.count(B) || !B->pred_empty() || B == &MF.front() ||
        B->hasAddressTaken() || B->isEHPad())
      continue;
    Erased.insert(B);
    SmallVector<MachineBasicBlock *, 2> Succs(B->successors());
    for (MachineBasicBlock *S : Succs) {
      B->removeSuccessor(S);
      Orphans.push_back(S);
    }
    B->eraseFromParent();
  }
  return Changed;
}

FunctionPass *llvm::createW65816ReturnPopMerge() {
  return new W65816ReturnPopMerge();
}
