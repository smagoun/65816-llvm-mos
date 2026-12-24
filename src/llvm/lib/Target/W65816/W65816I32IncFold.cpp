//===-- W65816I32IncFold.cpp - Fold i32 +/- 1 into INC/DEC + skip ---------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Pre-emit peephole: detect the post-PEI 6-instruction sequence emitted
// for `i32 += 1` or `i32 -= 1` on a value whose halves live in two stack-
// relative or direct-page slots, and rewrite it so the high half is only
// touched when the low half carries or borrows.
//
// Original (after PEI, pseudos still un-expanded), K = 1 / -1:
//   $a = LDA lo                         ; load lo half
//   $a = ADCi16imm $a, K                ; CLC + ADC #K
//   STA lo                              ; store lo
//   $a = LDA hi                         ; load hi half
//   $a = ADCEi16imm $a, 0 / -1          ; ADC (carry from lo)
//   STA hi                              ; store hi
//
// Cost: 28 cycles with stack-relative halves, 24 in the direct page.
//
// Increment:
//   $a = LDA lo
//   $a = INA_PSEUDO $a                  ; lo + 1 -- Z set iff it wrapped
//   STA lo                              ; STA leaves Z alone
//   INC_HI_IF_CARRY hi                  ; bne L ; <hi + 1> ; L:
//
// Decrement:
//   $a = LDA lo                         ; Z set iff lo is 0 ...
//   DEC_HI_IF_BORROW hi                 ; ... so it borrows: bne L ; <hi - 1> ; L:
//   $a = DEA_PSEUDO $a
//   STA lo
//
// No carry / borrow (the common case): 15 cycles on the stack, 13 in the
// direct page (where StackRelToImg also turns the increment's
// LDA / INA / STA into INC dp).
//
// The late instance of the pass, after the stack slots have moved to the
// direct page, does the other steps a far pointer takes (K = 2 for an
// `int *`, -2, the size of a struct ...):
//   $a = LDA lo
//   $a = ADCi16imm $a, K
//   STA lo                              ; STA leaves C alone
//   INC_HI_IF_CSET hi                   ; bcc L ; <hi + 1> ; L:
// and for a negative K, whose high half is -1,
//   DEC_HI_IF_CCLR hi                   ; bcs L ; <hi - 1> ; L:
// 3 cycles for the high half instead of 11 in the direct page or 13.
//
// The rewrite leaves A holding the low half (or, on the stack-relative
// carry path, the high half) where the original left the high half, and
// leaves different flags; it only fires when nothing reads either before
// they are rewritten.
//===----------------------------------------------------------------------===//

#include "W65816.h"
#include "W65816InstrInfo.h"
#include "W65816Subtarget.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/Support/Debug.h"

using namespace llvm;

#define DEBUG_TYPE "w65816-i32-inc-fold"

namespace {
class W65816I32IncFold : public MachineFunctionPass {
public:
  static char ID;
  W65816I32IncFold(bool Late = false) : MachineFunctionPass(ID), Late(Late) {}
  bool runOnMachineFunction(MachineFunction &MF) override;
  StringRef getPassName() const override {
    return "W65816 i32 +/- 1 -> INC/DEC + conditional skip";
  }
  void getAnalysisUsage(AnalysisUsage &AU) const override {
    MachineFunctionPass::getAnalysisUsage(AU);
  }

private:
  bool Late;
};

// Where one half lives: a stack-relative offset or a direct-page address.
struct HalfLoc {
  bool IsDP = false;
  int64_t Addr = 0;
  bool operator==(const HalfLoc &O) const {
    return IsDP == O.IsDP && Addr == O.Addr;
  }
};

// The matched sequence.
struct I32Step {
  bool IsDec = false;
  HalfLoc Lo, Hi;
  MachineInstr *LdaLo = nullptr, *AdcLo = nullptr, *StaLo = nullptr;
  MachineInstr *LdaHi = nullptr, *AdcHi = nullptr, *StaHi = nullptr;
  MachineBasicBlock::iterator End;
};
} // namespace

char W65816I32IncFold::ID = 0;

INITIALIZE_PASS(W65816I32IncFold, DEBUG_TYPE,
                "W65816 i32 +/- 1 fold", false, false)

static bool loadLoc(const MachineInstr &MI, HalfLoc &L) {
  if (MI.getOpcode() != W65816::LDA_StackRel &&
      MI.getOpcode() != W65816::LDA_DP)
    return false;
  if (MI.getNumOperands() < 1 || !MI.getOperand(0).isImm())
    return false;
  L.IsDP = MI.getOpcode() == W65816::LDA_DP;
  L.Addr = MI.getOperand(0).getImm();
  return true;
}

static bool storesTo(const MachineInstr &MI, const HalfLoc &L) {
  unsigned Want = L.IsDP ? W65816::STA_DP : W65816::STA_StackRel;
  return MI.getOpcode() == Want && MI.getNumOperands() >= 1 &&
         MI.getOperand(0).isImm() && MI.getOperand(0).getImm() == L.Addr;
}

static bool adcImm(const MachineInstr &MI, unsigned Opc, int64_t &K) {
  if (MI.getOpcode() != Opc || MI.getNumOperands() < 3 ||
      !MI.getOperand(2).isImm())
    return false;
  K = MI.getOperand(2).getImm() & 0xFFFF;
  return true;
}

// Match the 6-instruction sequence at It.  Tolerates TAX/TXA pairs where
// the increment fold always has (regalloc inserts them as spurious A-save
// brackets around STAfi's conservative Defs=[A]); they are collected into
// KillMe so the rewrite can erase them too.
static bool matchI32Step(MachineBasicBlock::iterator It,
                         MachineBasicBlock::iterator End, bool AnyStep,
                         I32Step &S,
                         SmallVectorImpl<MachineInstr *> &KillMe) {
  auto skipDebug = [&]() {
    while (It != End && It->isDebugInstr())
      ++It;
  };
  auto skipTaxTxa = [&]() {
    while (It != End && (It->isDebugInstr() ||
                         It->getOpcode() == W65816::TAX ||
                         It->getOpcode() == W65816::TXA)) {
      if (!It->isDebugInstr())
        KillMe.push_back(&*It);
      ++It;
    }
  };
  int64_t K = 0;
  skipDebug();
  if (It == End || !loadLoc(*It, S.Lo))
    return false;
  S.LdaLo = &*It++;
  skipTaxTxa();
  if (It == End || !adcImm(*It, W65816::ADCi16imm, K) ||
      (!AnyStep && K != 1 && K != 0xFFFF))
    return false;
  S.IsDec = K == 0xFFFF;
  S.AdcLo = &*It++;
  skipDebug();
  if (It == End || !storesTo(*It, S.Lo))
    return false;
  S.StaLo = &*It++;
  skipTaxTxa();
  if (It == End || !loadLoc(*It, S.Hi) || S.Hi == S.Lo)
    return false;
  S.LdaHi = &*It++;
  skipDebug();
  if (It == End || !adcImm(*It, W65816::ADCEi16imm, K))
    return false;
  if (AnyStep) {
    if (K != 0 && K != 0xFFFF)
      return false;
    S.IsDec = K == 0xFFFF;
  } else if (K != (S.IsDec ? 0xFFFF : 0)) {
    return false;
  }
  S.AdcHi = &*It++;
  skipDebug();
  if (It == End || !storesTo(*It, S.Hi))
    return false;
  S.StaHi = &*It++;
  S.End = It;
  // The TAX/TXA brackets only ever sat around the increment's stores; a
  // decrement that needs them is left alone rather than trusting that.
  return (!AnyStep && !S.IsDec) || KillMe.empty();
}

// A full 16-bit definition of A that reads nothing: after one of these
// neither the old A nor the old N/Z can be observed.
static bool isFreshALoad(unsigned Opc) {
  switch (Opc) {
  case W65816::LDA_StackRel: case W65816::LDA_DP: case W65816::LDA_Abs:
  case W65816::LDA_Long: case W65816::LDA_Imm16: case W65816::LDAi16imm:
  case W65816::LDAabs: case W65816::LDA_DPIndLongY:
  case W65816::TXA: case W65816::TYA: case W65816::PLA:
    return true;
  default:
    return false;
  }
}

// Stores and moves the scan may step over: they neither read A nor read
// the flags.
static bool isAAndFlagNeutral(unsigned Opc) {
  switch (Opc) {
  case W65816::STX_DP: case W65816::STY_DP: case W65816::STZ_DP:
  case W65816::STX_Abs: case W65816::STY_Abs: case W65816::LDX_Imm16:
  case W65816::LDY_Imm16: case W65816::LDXi16imm: case W65816::BRA:
    return true;
  default:
    return false;
  }
}

// True when A and the N/Z flags left by the sequence are dead: the next
// thing that touches either is a fresh load of A, in this block or, past
// its end, at the head of every successor.
static bool accAndNZDeadFrom(MachineBasicBlock &MBB,
                             MachineBasicBlock::iterator It, bool InSucc) {
  for (; It != MBB.end(); ++It) {
    if (It->isDebugInstr())
      continue;
    if (isFreshALoad(It->getOpcode()))
      return true;
    if (!isAAndFlagNeutral(It->getOpcode()))
      return false;
  }
  if (InSucc || MBB.succ_empty())
    return false;
  for (MachineBasicBlock *Succ : MBB.successors())
    if (!accAndNZDeadFrom(*Succ, Succ->begin(), true))
      return false;
  return true;
}

bool W65816I32IncFold::runOnMachineFunction(MachineFunction &MF) {
  if (skipFunction(MF.getFunction())) return false;
  const auto &STI = MF.getSubtarget<W65816Subtarget>();
  const auto *TII = STI.getInstrInfo();
  bool Changed = false;

  for (MachineBasicBlock &MBB : MF) {
    auto It = MBB.begin();
    while (It != MBB.end()) {
      I32Step S;
      SmallVector<MachineInstr *, 4> KillMe;
      if (!matchI32Step(It, MBB.end(), Late, S, KillMe)) {
        ++It;
        continue;
      }
      // The high half's carry-out (C, V) must be dead too.  Its readers
      // (a following ADC/SBC, a BCC/BCS) all model their use of P, so the
      // def's dead flag is the proof.
      MachineOperand *PDef =
          S.AdcHi->findRegisterDefOperand(W65816::P, /*TRI=*/nullptr);
      if (!PDef || !PDef->isDead() ||
          !accAndNZDeadFrom(MBB, S.End, false)) {
        ++It;
        continue;
      }
      // Erase any spurious TAX/TXA pseudo-saves we tolerated inside
      // the pattern.  These are dead because STAfi's Defs=[A] was
      // a conservative over-approximation; the A-source path preserves
      // A in the actual asm.
      for (MachineInstr *MI : KillMe)
        MI->eraseFromParent();
      DebugLoc DL = S.AdcLo->getDebugLoc();
      if (Late) {
        unsigned Opc = S.IsDec ? (S.Hi.IsDP ? W65816::DEC_HI_IF_CCLR_DP
                                            : W65816::DEC_HI_IF_CCLR_StackRel)
                               : (S.Hi.IsDP ? W65816::INC_HI_IF_CSET_DP
                                            : W65816::INC_HI_IF_CSET_StackRel);
        BuildMI(MBB, S.LdaHi->getIterator(), DL, TII->get(Opc))
            .addImm(S.Hi.Addr);
        S.LdaHi->eraseFromParent();
        S.AdcHi->eraseFromParent();
        S.StaHi->eraseFromParent();
        Changed = true;
        It = S.End;
        continue;
      }
      if (S.IsDec) {
        // lda lo ; DEC_HI_IF_BORROW hi ; dea ; sta lo
        BuildMI(MBB, S.AdcLo->getIterator(), DL,
                TII->get(S.Hi.IsDP ? W65816::DEC_HI_IF_BORROW_DP
                                   : W65816::DEC_HI_IF_BORROW_StackRel))
            .addImm(S.Hi.Addr);
        BuildMI(MBB, S.AdcLo->getIterator(), DL, TII->get(W65816::DEA_PSEUDO),
                W65816::A)
            .addReg(W65816::A);
      } else {
        // lda lo ; ina ; sta lo ; INC_HI_IF_CARRY hi
        BuildMI(MBB, S.AdcLo->getIterator(), DL, TII->get(W65816::INA_PSEUDO),
                W65816::A)
            .addReg(W65816::A);
        BuildMI(MBB, S.LdaHi->getIterator(), DL,
                TII->get(S.Hi.IsDP ? W65816::INC_HI_IF_CARRY_DP
                                   : W65816::INC_HI_IF_CARRY_StackRel))
            .addImm(S.Hi.Addr);
      }
      S.AdcLo->eraseFromParent();
      S.LdaHi->eraseFromParent();
      S.AdcHi->eraseFromParent();
      S.StaHi->eraseFromParent();
      Changed = true;
      It = S.End;
    }
  }
  return Changed;
}

FunctionPass *llvm::createW65816I32IncFold(bool Late) {
  return new W65816I32IncFold(Late);
}
