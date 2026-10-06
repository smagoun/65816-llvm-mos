//===-- W65816SinkLoopInc.cpp - Sink loop-carried increments -------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Pre-RA, SSA: move a loop-carried increment below the last use of the
// value it increments, within its block.
//
// `while (p != end) s += *p++;` reaches register allocation as
//
//   %p    = PHI %p0, %bb.pre, %next, %bb.loop
//   %next = ADCi16imm %p, 1          ; low half       (the scheduler puts
//   %nh   = ADCEi16imm %ph, 0        ; high half       the step first)
//   ... load through %p:%ph ...
//   ... compare %next:%nh with end ...
//
// %p is still live when %next is defined, so the coalescer cannot give the
// two one home: PHI elimination's back-edge copy (`%p = COPY %next`, four
// instructions for a far pointer) stays in every trip, and the step cannot
// become an in-place `inc dp ; bne ; inc dp+2` (W65816I32IncFold).  Moved
// below the last use of %p, the step starts where %p ends.
//
// Conditions: the step is ADCi16imm / SBCi16imm by a constant, or INA /
// DEA, whose input is a PHI that takes the step's result back from this
// block or one it runs straight into; an ADCE / SBCE right behind it (the high half, reading the carry)
// moves with it and must have the same shape.  Nothing between the step
// and its new place may read the step's result.  The step lands after the
// old value's last use -- counting a far-pointer access that goes through
// a stack temporary or $E0 / $E2 staged from it -- and after any physical
// A / X / Y live range open there, and only where the flags are dead (the
// steps set them).
//
// Also an i16 counter's `i++` whose old value is read after it (an index,
// a call argument) stops overlapping its successor: Lua's luaV_execute
// allocates with greedy again (it needed the basic-allocator fallback).
//
//===----------------------------------------------------------------------===//

#include "W65816.h"
#include "W65816InstrInfo.h"
#include "W65816Subtarget.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/Support/Debug.h"

using namespace llvm;

#define DEBUG_TYPE "w65816-sink-loop-inc"

namespace {

class W65816SinkLoopInc : public MachineFunctionPass {
public:
  static char ID;
  W65816SinkLoopInc() : MachineFunctionPass(ID) {}
  StringRef getPassName() const override {
    return "W65816 sink loop-carried increments";
  }
  void getAnalysisUsage(AnalysisUsage &AU) const override {
    AU.setPreservesCFG();
    MachineFunctionPass::getAnalysisUsage(AU);
  }
  bool runOnMachineFunction(MachineFunction &MF) override;
};

} // namespace

char W65816SinkLoopInc::ID = 0;

INITIALIZE_PASS(W65816SinkLoopInc, DEBUG_TYPE,
                "W65816 sink loop-carried increments", false, false)

FunctionPass *llvm::createW65816SinkLoopInc() {
  return new W65816SinkLoopInc();
}

// The step `Def = OP Cur, imm` (OP one of Opcs): Cur, or an invalid
// register when MI is not one or Cur is not a PHI taking Def back from MI's
// block.
static Register stepInput(const MachineInstr &MI,
                          std::initializer_list<unsigned> Opcs,
                          const MachineRegisterInfo &MRI) {
  bool IncDec = MI.getOpcode() == W65816::INA_PSEUDO ||
                MI.getOpcode() == W65816::DEA_PSEUDO;
  if (!llvm::is_contained(Opcs, MI.getOpcode()) || MI.getNumOperands() < 2 ||
      !MI.getOperand(0).isReg() || !MI.getOperand(1).isReg() ||
      (!IncDec && (MI.getNumOperands() < 3 || !MI.getOperand(2).isImm())))
    return Register();
  Register Def = MI.getOperand(0).getReg();
  Register Cur = MI.getOperand(1).getReg();
  if (!Def.isVirtual() || !Cur.isVirtual())
    return Register();
  const MachineInstr *Phi = MRI.getVRegDef(Cur);
  if (!Phi || !Phi->isPHI())
    return Register();
  // The back edge may leave from a block MI's block runs straight into:
  // a latch whose test was split in two (`while (*p && state != k)`,
  // CoreMark's core_state_transition) ends MI's block on the first test
  // and the loop on the second.
  auto reachedFromMI = [&](const MachineBasicBlock *B) {
    for (unsigned Hops = 0; B && Hops < 3; ++Hops) {
      if (B == MI.getParent())
        return true;
      B = B->pred_size() == 1 ? *B->pred_begin() : nullptr;
    }
    return false;
  };
  for (unsigned I = 1; I + 1 < Phi->getNumOperands(); I += 2)
    if (Phi->getOperand(I).getReg() == Def &&
        reachedFromMI(Phi->getOperand(I + 1).getMBB()))
      return Cur;
  return Register();
}

static bool readsP(const MachineInstr &MI) {
  return MI.readsRegister(W65816::P, /*TRI=*/nullptr);
}

static bool definesP(const MachineInstr &MI) {
  return MI.definesRegister(W65816::P, /*TRI=*/nullptr);
}

bool W65816SinkLoopInc::runOnMachineFunction(MachineFunction &MF) {
  if (skipFunction(MF.getFunction()))
    return false;
  MachineRegisterInfo &MRI = MF.getRegInfo();
  if (!MRI.isSSA())
    return false;
  bool Changed = false;
  for (MachineBasicBlock &MBB : MF) {
    SmallVector<MachineInstr *, 4> Steps;
    for (MachineInstr &MI : MBB)
      if (stepInput(MI,
                    {W65816::ADCi16imm, W65816::SBCi16imm, W65816::INA_PSEUDO,
                     W65816::DEA_PSEUDO},
                    MRI))
        Steps.push_back(&MI);
    for (MachineInstr *Step : Steps) {
      // The group: the step, and the high half reading its carry.
      SmallVector<MachineInstr *, 2> Group{Step};
      SmallVector<Register, 2> Olds{Step->getOperand(1).getReg()};
      SmallVector<Register, 2> News{Step->getOperand(0).getReg()};
      auto Next = std::next(Step->getIterator());
      while (Next != MBB.end() && Next->isDebugInstr())
        ++Next;
      if (Next != MBB.end() && readsP(*Next)) {
        Register Hi =
            stepInput(*Next, {W65816::ADCEi16imm, W65816::SBCEi16imm}, MRI);
        if (!Hi || !Next->registerDefIsDead(W65816::P, nullptr))
          continue;
        Group.push_back(&*Next);
        Olds.push_back(Hi);
        News.push_back(Next->getOperand(0).getReg());
      } else if (!Step->registerDefIsDead(W65816::P, nullptr)) {
        // Someone might read the step's own flags.
        bool Read = false;
        for (auto It = std::next(Step->getIterator()); It != MBB.end(); ++It) {
          if (readsP(*It)) {
            Read = true;
            break;
          }
          if (definesP(*It))
            break;
        }
        if (Read)
          continue;
      }
      // The last use of an old value, before any use of a new one.  A far
      // pointer access stores the pointer's halves to stack temporaries
      // (STAfi), stages them into $E0 / $E2 from there (`$a = LDAfi ;
      // STA_DP $E0`) and goes through [$E0],Y, so a read of a slot an old
      // value was stored to, and an access through a direct-page word it
      // was staged to, are uses of it too.
      auto uses = [&](const MachineInstr &MI, ArrayRef<Register> Regs) {
        for (Register R : Regs)
          if (MI.readsVirtualRegister(R))
            return true;
        return false;
      };
      const TargetInstrInfo *TII = MF.getSubtarget().getInstrInfo();
      SmallVector<int, 4> OldSlots;
      SmallVector<int64_t, 4> OldDP;
      bool AFromOld = false;
      auto readsOldSlot = [&](const MachineInstr &MI) {
        for (const MachineOperand &MO : MI.operands())
          if (MO.isFI() && llvm::is_contained(OldSlots, MO.getIndex()))
            return true;
        return false;
      };
      auto throughOldDP = [&](const MachineInstr &MI) {
        return TII->getName(MI.getOpcode()).contains("_DPInd") &&
               MI.getOperand(0).isImm() &&
               llvm::is_contained(OldDP, MI.getOperand(0).getImm());
      };
      MachineInstr *LastOld = nullptr;
      for (auto It = std::next(Group.back()->getIterator());
           It != MBB.end() && !It->isTerminator(); ++It) {
        if (uses(*It, News))
          break;
        if (It->getOpcode() == W65816::STAfi && It->getOperand(1).isFI() &&
            uses(*It, Olds)) {
          OldSlots.push_back(It->getOperand(1).getIndex());
          LastOld = &*It;
          continue;
        }
        if (It->getOpcode() == W65816::STA_DP && AFromOld &&
            It->getOperand(0).isImm()) {
          OldDP.push_back(It->getOperand(0).getImm());
          LastOld = &*It;
          continue;
        }
        bool Old = uses(*It, Olds) || readsOldSlot(*It) || throughOldDP(*It);
        if (It->definesRegister(W65816::A, nullptr))
          AFromOld = Old && It->getOpcode() == W65816::LDAfi;
        if (Old)
          LastOld = &*It;
      }
      if (!LastOld)
        continue;
      // Land where A, X and Y are not live as physical registers: the
      // staging moves the pointer through A (`$a = LDAfi ; STA_DP $E0,
      // implicit $a`), and a step needing A in between cannot be
      // allocated.  Advance past each such physical live range, never
      // past a use of a new value or into the terminators.
      const TargetRegisterInfo *TRI = MF.getSubtarget().getRegisterInfo();
      auto physReader = [&](MachineBasicBlock::iterator At) -> MachineInstr * {
        for (MCRegister R : {W65816::A, W65816::X, W65816::Y})
          for (auto It = At; It != MBB.end(); ++It) {
            if (It->readsRegister(R, TRI))
              return &*It;
            if (It->definesRegister(R, TRI))
              break;
          }
        return nullptr;
      };
      auto IP = std::next(LastOld->getIterator());
      bool Blocked = false;
      while (MachineInstr *Reader = physReader(IP)) {
        for (auto It = IP; !Blocked && It != std::next(Reader->getIterator());
             ++It)
          Blocked = It->isTerminator() || uses(*It, News);
        if (Blocked)
          break;
        IP = std::next(Reader->getIterator());
      }
      if (Blocked)
        continue;
      // The flags must be dead where the group lands (INA / DEA model no
      // P def but set N / Z all the same).  Flags that may flow out of the
      // block count as live.
      bool PLive = true;
      for (auto It = IP; It != MBB.end(); ++It) {
        if (readsP(*It))
          break;
        if (definesP(*It)) {
          PLive = false;
          break;
        }
      }
      if (PLive)
        continue;
      for (MachineInstr *MI : Group)
        MBB.splice(IP, &MBB, MI->getIterator());
      for (Register R : Olds)
        MRI.clearKillFlags(R);
      LLVM_DEBUG(dbgs() << "sank step to after " << *LastOld);
      Changed = true;
    }
  }
  return Changed;
}
