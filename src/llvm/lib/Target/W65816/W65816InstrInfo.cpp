//===-- W65816InstrInfo.cpp - W65816 Instruction Information --------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Skeleton instruction-info implementation.  Real register copy and stack
// spill/reload lowering will be added once the instruction set is described.
//
//===----------------------------------------------------------------------===//

#include "W65816InstrInfo.h"
#include "W65816.h"
#include "W65816Subtarget.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/IR/GlobalVariable.h"
#include "llvm/Support/ErrorHandling.h"

using namespace llvm;

#define GET_INSTRINFO_CTOR_DTOR
#include "W65816GenInstrInfo.inc"

void W65816InstrInfo::anchor() {}

// Expand STB_DPIndLongY -> SEP #$20 ; sta [dp],y ; REP #$20 and
// LDB_DPIndLongY -> SEP #$20 ; lda [dp],y ; REP #$20.  Runs in the
// post-RA pseudo-expansion pass (after the fast/greedy allocator, before
// SepRepCleanup and the AsmPrinter).  Keeping the byte access as a single
// pseudo through register allocation is what fixes the -O0 miscompile: the
// fast allocator used to wedge a 16-bit reload between a hand-emitted SEP
// and REP, running it in M=8 and truncating a live value.  Expanding here
// (rather than at the AsmPrinter) leaves real SEP/STA/REP MIs so the SEP/
// REP coalescer and the AsmPrinter's LDAi8imm mode-tracking behave exactly
// as they did for the old three-instruction form.
bool W65816InstrInfo::expandPostRAPseudo(MachineInstr &MI) const {
  if (MI.getOpcode() == W65816::LDAimg) {
    BuildMI(*MI.getParent(), MI, MI.getDebugLoc(), get(W65816::LDA_DP))
        .addImm(W65816Helpers::imgDPAddr(MI.getOperand(1).getReg()));
    MI.eraseFromParent();
    return true;
  }
  unsigned Access;
  switch (MI.getOpcode()) {
  case W65816::STB_DPIndLongY:
    Access = W65816::STA_DPIndLongY;
    break;
  case W65816::LDB_DPIndLongY:
    Access = W65816::LDA_DPIndLongY;
    break;
  default:
    return false;
  }
  MachineBasicBlock &MBB = *MI.getParent();
  DebugLoc DL = MI.getDebugLoc();
  int64_t Addr = MI.getOperand(0).getImm();
  BuildMI(MBB, MI, DL, get(W65816::SEP)).addImm(0x20);
  BuildMI(MBB, MI, DL, get(Access)).addImm(Addr);
  BuildMI(MBB, MI, DL, get(W65816::REP)).addImm(0x20);
  MI.eraseFromParent();
  return true;
}

W65816InstrInfo::W65816InstrInfo(const W65816Subtarget &STI)
    : W65816GenInstrInfo(STI, RI, W65816::ADJCALLSTACKDOWN,
                         W65816::ADJCALLSTACKUP),
      RI() {}

// Shared helpers exposed via W65816InstrInfo.h.  See the namespace
// comment there for usage notes.
namespace llvm {
namespace W65816Helpers {

int imgDPAddr(unsigned Reg) {
  switch (Reg) {
  case W65816::IMG0:  return 0xD0;
  case W65816::IMG1:  return 0xD2;
  case W65816::IMG2:  return 0xD4;
  case W65816::IMG3:  return 0xD6;
  case W65816::IMG4:  return 0xD8;
  case W65816::IMG5:  return 0xDA;
  case W65816::IMG6:  return 0xDC;
  case W65816::IMG7:  return 0xDE;
  case W65816::IMG8:  return 0xC0;
  case W65816::IMG9:  return 0xC2;
  case W65816::IMG10: return 0xC4;
  case W65816::IMG11: return 0xC6;
  case W65816::IMG12: return 0xC8;
  case W65816::IMG13: return 0xCA;
  case W65816::IMG14: return 0xCC;
  case W65816::IMG15: return 0xCE;
  default: return -1;
  }
}


unsigned invertCondOpcode(unsigned Opc) {
  switch (Opc) {
  case W65816::BEQ: return W65816::BNE;
  case W65816::BNE: return W65816::BEQ;
  case W65816::BCS: return W65816::BCC;
  case W65816::BCC: return W65816::BCS;
  case W65816::BMI: return W65816::BPL;
  case W65816::BPL: return W65816::BMI;
  case W65816::BVS: return W65816::BVC;
  case W65816::BVC: return W65816::BVS;
  default: return 0;
  }
}


unsigned getDpOpcodeForStackRel(unsigned Opc) {
  switch (Opc) {
  case W65816::LDA_StackRel: return W65816::LDA_DP;
  case W65816::STA_StackRel: return W65816::STA_DP;
  case W65816::ADC_StackRel: return W65816::ADC_DP;
  case W65816::SBC_StackRel: return W65816::SBC_DP;
  case W65816::CMP_StackRel: return W65816::CMP_DP;
  case W65816::AND_StackRel: return W65816::AND_DP;
  case W65816::ORA_StackRel: return W65816::ORA_DP;
  case W65816::EOR_StackRel: return W65816::EOR_DP;
  default: return 0;
  }
}

bool isFarGlobal(const GlobalValue *GV) {
  const auto *Var =
      dyn_cast_or_null<GlobalVariable>(GV ? GV->getAliaseeObject() : nullptr);
  return Var && Var->hasSection() && Var->getSection().contains(".far");
}

unsigned getLongOpcodeForAbs(unsigned Opc) {
  switch (Opc) {
  case W65816::LDA_Abs:  return W65816::LDA_Long;
  case W65816::STA_Abs:  return W65816::STA_Long;
  case W65816::ADC_Abs:  return W65816::ADC_Long;
  case W65816::SBC_Abs:  return W65816::SBC_Long;
  case W65816::CMP_Abs:  return W65816::CMP_Long;
  case W65816::AND_Abs:  return W65816::AND_Long;
  case W65816::ORA_Abs:  return W65816::ORA_Long;
  case W65816::EOR_Abs:  return W65816::EOR_Long;
  case W65816::LDA_AbsX: return W65816::LDA_LongX;
  case W65816::STA_AbsX: return W65816::STA_LongX;
  case W65816::ADC_AbsX: return W65816::ADC_LongX;
  case W65816::SBC_AbsX: return W65816::SBC_LongX;
  case W65816::CMP_AbsX: return W65816::CMP_LongX;
  case W65816::AND_AbsX: return W65816::AND_LongX;
  case W65816::ORA_AbsX: return W65816::ORA_LongX;
  case W65816::EOR_AbsX: return W65816::EOR_LongX;
  default: return 0;
  }
}

bool isTiedAcc16Consumer(unsigned Opc) {
  switch (Opc) {
  case W65816::ADCfi:
  case W65816::SBCfi:
  case W65816::ANDfi:
  case W65816::ORAfi:
  case W65816::EORfi:
  case W65816::ADCabs:
  case W65816::SBCabs:
  case W65816::ADCi16imm:
  case W65816::SBCi16imm:
  case W65816::ANDi16imm:
  case W65816::ORAi16imm:
  case W65816::EORi16imm:
    return true;
  default:
    return false;
  }
}


bool hasTiedAcc16Src(const MachineInstr &MI) {
  if (!isTiedAcc16Consumer(MI.getOpcode())) return false;
  for (unsigned i = 0; i < MI.getNumOperands(); ++i) {
    const MachineOperand &MO = MI.getOperand(i);
    if (!MO.isReg() || !MO.isUse()) continue;
    if (MI.isRegTiedToDefOperand(i)) return true;
  }
  return false;
}


// One block of aLiveFrom: 1 when A is read from From on, 0 when it is
// overwritten first, -1 when the scan reaches the end of the block.
// Conservative -- anything not known to leave A alone or to write all of
// it without reading it counts as a read, as does a SEP / REP (an 8-bit
// load writes half of A).  A non-A LDAfi / STAfi further on counts as
// leaving A alone: it saves A itself when A is read after it, and when A
// is not, A is dead here too.
static int scanALive(const MachineBasicBlock &MBB,
                     MachineBasicBlock::const_iterator From) {
  const TargetRegisterInfo *TRI =
      MBB.getParent()->getSubtarget().getRegisterInfo();
  for (auto It = From; It != MBB.end(); ++It) {
    const MachineInstr &N = *It;
    if (N.isDebugInstr())
      continue;
    switch (N.getOpcode()) {
    case W65816::LDAfi:
      if (N.getOperand(0).getReg() == W65816::A)
        return 0;
      continue;
    case W65816::STAfi:
    case W65816::STA8fi:
      if (N.getOperand(0).getReg() == W65816::A)
        return 1;
      continue;
    // Write all of A (in 16-bit M) and read nothing of it.
    case W65816::LDA_StackRel: case W65816::LDA_DP: case W65816::LDA_Abs:
    case W65816::LDA_Long: case W65816::LDA_Imm16: case W65816::LDAi16imm:
    case W65816::LDAi16imm_bank: case W65816::LDAabs:
    case W65816::LDA_DPIndLongY: case W65816::LDAimg:
    case W65816::TXA: case W65816::TYA: case W65816::TSC: case W65816::TDC:
    case W65816::PLA:
      return 0;
    // Leave A alone.
    case W65816::LDX_Imm16: case W65816::LDX_DP: case W65816::LDX_Abs:
    case W65816::LDY_Imm16: case W65816::LDY_DP: case W65816::LDY_Abs:
    case W65816::LDXi16imm:
    case W65816::STX_DP: case W65816::STX_Abs:
    case W65816::STY_DP: case W65816::STY_Abs:
    case W65816::STZ_DP: case W65816::STZ_Abs:
    case W65816::INX: case W65816::DEX: case W65816::INY: case W65816::DEY:
    case W65816::PHX: case W65816::PHY: case W65816::PLX: case W65816::PLY:
    case W65816::CLC: case W65816::SEC: case W65816::PHP: case W65816::PLP:
      continue;
    default:
      break;
    }
    if (N.readsRegister(W65816::A, TRI))
      return 1;
    // A call that clobbers A (by def or register mask) ends its life; one
    // that preserves it, like a direct branch, leaves A alone.
    if (N.isCall()) {
      if (N.modifiesRegister(W65816::A, TRI))
        return 0;
      continue;
    }
    if (N.isReturn())
      return 0;
    if (N.isBranch() && !N.isIndirectBranch())
      continue;
    if (N.isCopy()) {
      Register Dst = N.getOperand(0).getReg();
      Register Src = N.getOperand(1).getReg();
      if (Src == W65816::A)
        return 1;
      if (Dst == W65816::A)
        return 0;
      // IMG <-> IMG / X / Y copies leave A alone (IMG to IMG goes
      // through A inside PHA / PLA); X <-> Y goes through A.
      if ((Dst == W65816::X || Dst == W65816::Y) &&
          (Src == W65816::X || Src == W65816::Y))
        return 1;
      continue;
    }
    return 1;
  }
  return -1;
}


bool aLiveFrom(const MachineBasicBlock &MBB,
               MachineBasicBlock::const_iterator From) {
  int R = scanALive(MBB, From);
  if (R >= 0)
    return R == 1;
  // Off the end: live when any successor reads A before writing it.  A
  // block re-entered from the top was already scanned from there, so a
  // loop back adds nothing; past the budget, assume a read.
  SmallVector<const MachineBasicBlock *, 8> Work;
  SmallPtrSet<const MachineBasicBlock *, 8> Seen;
  const MachineBasicBlock *B = &MBB;
  unsigned Budget = 8;
  for (;;) {
    if (B->succ_empty())
      return true;
    for (const MachineBasicBlock *S : B->successors())
      if (Seen.insert(S).second)
        Work.push_back(S);
    do {
      if (Work.empty())
        return false;
      if (Budget-- == 0)
        return true;
      B = Work.pop_back_val();
      R = scanALive(*B, B->begin());
      if (R == 1)
        return true;
    } while (R == 0);
  }
}


namespace {
// The ways to release stack, in the order a tie in cost prefers them.
enum ReleaseForm { RelNone, RelPly, RelPlx, RelAdc, RelAdcY, RelAdcX, RelAdcDp };
} // namespace

// Cycle and byte counts in 16-bit M and X: PLY / PLX 5 and 1 for two
// bytes; TSC / CLC / ADC # / TCS 9 and 6; TAY / TYA or TAX / TXA around
// that 13 and 8; STA $E0 / LDA $E0 around it 17 and 10.
static ReleaseForm pickRelease(int64_t Bytes, bool KeepA, bool KeepX,
                               bool KeepY, unsigned &Cost) {
  Cost = 0;
  if (Bytes <= 0)
    return RelNone;
  ReleaseForm Best = RelAdcDp;
  Cost = cycleByteCost(17, 10);
  auto Try = [&](ReleaseForm F, unsigned Cycles, unsigned Size) {
    unsigned C = cycleByteCost(Cycles, Size);
    if (C < Cost) {
      Cost = C;
      Best = F;
    }
  };
  unsigned Pulls = Bytes / 2;
  if (Bytes % 2 == 0 && Bytes <= 32) {
    if (!KeepY)
      Try(RelPly, 5 * Pulls, Pulls);
    else if (!KeepX)
      Try(RelPlx, 5 * Pulls, Pulls);
  }
  if (!KeepA)
    Try(RelAdc, 9, 6);
  else if (!KeepY)
    Try(RelAdcY, 13, 8);
  else if (!KeepX)
    Try(RelAdcX, 13, 8);
  return Best;
}


unsigned stackReleaseCost(int64_t Bytes, bool KeepA, bool KeepX, bool KeepY) {
  unsigned Cost;
  pickRelease(Bytes, KeepA, KeepX, KeepY, Cost);
  return Cost;
}


void emitStackRelease(MachineBasicBlock &MBB, MachineBasicBlock::iterator I,
                      const DebugLoc &DL, const TargetInstrInfo &TII,
                      int64_t Bytes, bool KeepA, bool KeepX, bool KeepY) {
  unsigned Cost;
  ReleaseForm F = pickRelease(Bytes, KeepA, KeepX, KeepY, Cost);
  if (F == RelNone)
    return;
  if (F == RelPly || F == RelPlx) {
    for (int64_t i = 0; i < Bytes / 2; ++i)
      BuildMI(MBB, I, DL, TII.get(F == RelPly ? W65816::PLY : W65816::PLX));
    return;
  }
  if (F == RelAdcY)
    BuildMI(MBB, I, DL, TII.get(W65816::TAY));
  else if (F == RelAdcX)
    BuildMI(MBB, I, DL, TII.get(W65816::TAX));
  else if (F == RelAdcDp)
    BuildMI(MBB, I, DL, TII.get(W65816::STA_DP)).addImm(0xE0);
  BuildMI(MBB, I, DL, TII.get(W65816::TSC));
  BuildMI(MBB, I, DL, TII.get(W65816::CLC));
  BuildMI(MBB, I, DL, TII.get(W65816::ADC_Imm16)).addImm(Bytes);
  BuildMI(MBB, I, DL, TII.get(W65816::TCS));
  if (F == RelAdcY)
    BuildMI(MBB, I, DL, TII.get(W65816::TYA));
  else if (F == RelAdcX)
    BuildMI(MBB, I, DL, TII.get(W65816::TXA));
  else if (F == RelAdcDp)
    BuildMI(MBB, I, DL, TII.get(W65816::LDA_DP)).addImm(0xE0);
}

} // namespace W65816Helpers
} // namespace llvm

void W65816InstrInfo::copyPhysReg(MachineBasicBlock &MBB,
                                  MachineBasicBlock::iterator I,
                                  const DebugLoc &DL, Register DestReg,
                                  Register SrcReg, bool KillSrc,
                                  bool RenamableDest, bool RenamableSrc) const {
  if (DestReg == SrcReg)
    return;
  // A → X / X → A via TAX / TXA.  Used by i32 return ABI (lo in A, hi
  // in X) and by callers reading split-i32 results.  Both instructions
  // are 16-bit when M=0/X=0; that matches our default mode.
  if (DestReg == W65816::X && SrcReg == W65816::A) {
    BuildMI(MBB, I, DL, get(W65816::TAX));
    return;
  }
  if (DestReg == W65816::A && SrcReg == W65816::X) {
    BuildMI(MBB, I, DL, get(W65816::TXA));
    return;
  }
  // A → Y / Y → A via TAY / TYA.  Same M/X width caveat.
  if (DestReg == W65816::Y && SrcReg == W65816::A) {
    BuildMI(MBB, I, DL, get(W65816::TAY));
    return;
  }
  if (DestReg == W65816::A && SrcReg == W65816::Y) {
    BuildMI(MBB, I, DL, get(W65816::TYA));
    return;
  }
  // Name the register these read or write, which their descriptions do not:
  // SpillToX took A for dead before a copy to the direct page and deleted the
  // instruction that loaded it.
  //
  // A → IMGn / IMGn → A: STA dp / LDA dp.  IMGn is DP-backed at fixed
  // addresses $D0..$DE — see W65816Helpers::imgDPAddr above.
  int srcImg = W65816Helpers::imgDPAddr(SrcReg);
  int dstImg = W65816Helpers::imgDPAddr(DestReg);
  // DPF0, the high 16 bits of an i64 return value, is one more such slot, at
  // $F0: LowerCall reads it and LowerReturn writes it by a CopyFromReg /
  // CopyToReg glued to the call or the return, so that nothing is merged or
  // reordered across them.  The coalescer may put any register at the other
  // end.  A direct-page access matters: a plain ISD::STORE to 0xF0 became
  // `(d,s),y` through DBR, which broke with DBR != 0.
  if (SrcReg == W65816::DPF0)
    srcImg = 0xF0;
  if (DestReg == W65816::DPF0)
    dstImg = 0xF0;
  if (DestReg == W65816::A && srcImg >= 0) {
    BuildMI(MBB, I, DL, get(W65816::LDA_DP))
        .addImm(srcImg)
        .addReg(W65816::A, RegState::ImplicitDefine);
    return;
  }
  if (dstImg >= 0 && SrcReg == W65816::A) {
    BuildMI(MBB, I, DL, get(W65816::STA_DP))
        .addImm(dstImg)
        .addReg(W65816::A, RegState::Implicit);
    return;
  }
  // IMGn → IMGm: route through A, but PHA-bracket so A is preserved.
  // Without the bracket, regalloc could insert this COPY between a
  // def of A and the use of A (e.g. between `$a = COPY $img10` and
  // `STAfi $a, slot`, when both vregs are alive simultaneously and
  // the regalloc decides to shuffle img physregs in between).  The
  // unbracketed lda/sta clobbers A and the subsequent STAfi spills
  // garbage.  Observed under ptr32 + full IMG defs in the C++ try/
  // catch path: `*p = 42` after `__cxa_allocate_exception` stored
  // hi-half-of-ptr at lo-half-slot, breaking the indirect-long
  // address setup so 42 landed at the wrong place.
  //
  // PHA bracket cost: +PHA (3 cyc, 1 byte) + PLA (4 cyc, 1 byte) = +7
  // cyc, +2 bytes per IMG-IMG copy.  These are rare (regalloc usually
  // can avoid them by picking the same physreg for COPY's src and
  // dst), so the cost is small.
  if (srcImg >= 0 && dstImg >= 0) {
    BuildMI(MBB, I, DL, get(W65816::PHA));
    BuildMI(MBB, I, DL, get(W65816::LDA_DP))
        .addImm(srcImg)
        .addReg(W65816::A, RegState::ImplicitDefine);
    BuildMI(MBB, I, DL, get(W65816::STA_DP))
        .addImm(dstImg)
        .addReg(W65816::A, RegState::Implicit);
    BuildMI(MBB, I, DL, get(W65816::PLA));
    return;
  }
  // SP -> A via TSC.  Used by alloca / setjmp asm machinery.
  if (DestReg == W65816::A && SrcReg == W65816::SP) {
    BuildMI(MBB, I, DL, get(W65816::TSC));
    return;
  }
  // A -> SP via TCS.
  if (DestReg == W65816::SP && SrcReg == W65816::A) {
    BuildMI(MBB, I, DL, get(W65816::TCS));
    return;
  }
  // X <-> Y directly.  Not through A: nothing tells the register allocator
  // that a copy between the two would clobber it.
  if (DestReg == W65816::Y && SrcReg == W65816::X) {
    BuildMI(MBB, I, DL, get(W65816::TXY));
    return;
  }
  if (DestReg == W65816::X && SrcReg == W65816::Y) {
    BuildMI(MBB, I, DL, get(W65816::TYX));
    return;
  }
  // X → IMGn / IMGn → X: STX dp / LDX dp.  Used by the i64-first-arg
  // entry COPY (LowerFormalArguments routes arg0_ml through Img16 to
  // dodge the TXA-bridge-clobbers-A spill bug for udivmod-shaped
  // signatures).
  if (dstImg >= 0 && SrcReg == W65816::X) {
    BuildMI(MBB, I, DL, get(W65816::STX_DP))
        .addImm(dstImg)
        .addReg(W65816::X, RegState::Implicit);
    return;
  }
  if (DestReg == W65816::X && srcImg >= 0) {
    BuildMI(MBB, I, DL, get(W65816::LDX_DP))
        .addImm(srcImg)
        .addReg(W65816::X, RegState::ImplicitDefine);
    return;
  }
  // Y -> IMGn / IMGn -> Y: STY dp / LDY dp.  Symmetric with the X
  // case above.  Used by the i32-first-arg ABI's hi half (in X) and
  // by Wide32 pair copies that have one half in Y after the per-half
  // routing — see the lambda dispatch below.
  if (dstImg >= 0 && SrcReg == W65816::Y) {
    BuildMI(MBB, I, DL, get(W65816::STY_DP))
        .addImm(dstImg)
        .addReg(W65816::Y, RegState::Implicit);
    return;
  }
  if (DestReg == W65816::Y && srcImg >= 0) {
    BuildMI(MBB, I, DL, get(W65816::LDY_DP))
        .addImm(srcImg)
        .addReg(W65816::Y, RegState::ImplicitDefine);
    return;
  }
  // Wide32 (AX32 or IMG-pair) <-> Wide32 copy: split on sub_lo / sub_hi
  // and recurse.  Use a hand-written dispatch instead of getSubReg
  // because the MCRegisterInfo::getSubReg path crashes when called
  // from TargetInstrInfo::lowerCopy on regs that are not pair regs
  // (the table lookup walks past the end of the diff list).
  auto wide32Halves = [](Register R)
      -> std::pair<Register, Register> {
    switch (R) {
    case W65816::AX32:    return {W65816::A,     W65816::X};
    case W65816::IMG01:   return {W65816::IMG0,  W65816::IMG1};
    case W65816::IMG23:   return {W65816::IMG2,  W65816::IMG3};
    case W65816::IMG45:   return {W65816::IMG4,  W65816::IMG5};
    case W65816::IMG67:   return {W65816::IMG6,  W65816::IMG7};
    case W65816::IMG89:   return {W65816::IMG8,  W65816::IMG9};
    case W65816::IMG1011: return {W65816::IMG10, W65816::IMG11};
    case W65816::IMG1213: return {W65816::IMG12, W65816::IMG13};
    case W65816::IMG1415: return {W65816::IMG14, W65816::IMG15};
    default:              return {Register(),    Register()};
    }
  };
  auto [srcLo, srcHi] = wide32Halves(SrcReg);
  auto [dstLo, dstHi] = wide32Halves(DestReg);
  if (srcLo && srcHi && dstLo && dstHi) {
    // Wide32 -> Wide32.  Lo-first order is correct in every direction:
    //   AX32 -> IMG_pair  : STA dstLo (A live), then STX dstHi
    //   IMG_pair -> AX32  : LDA srcLo, then LDX srcHi (independent halves)
    //   IMG_pair -> IMG_pair : LDA/STA chain twice (A is only per-half scratch)
    copyPhysReg(MBB, I, DL, dstLo, srcLo, KillSrc,
                RenamableDest, RenamableSrc);
    copyPhysReg(MBB, I, DL, dstHi, srcHi, KillSrc,
                RenamableDest, RenamableSrc);
    return;
  }
  // Wide32 -> i16: take sub_lo of source.  Arises post-RA when an
  // EXTRACT_SUBREG was lowered as a parent-reg COPY (the SubRegIndex
  // is dropped by lowerCopy).
  if (srcLo && srcHi && !dstLo) {
    copyPhysReg(MBB, I, DL, DestReg, srcLo, KillSrc,
                RenamableDest, RenamableSrc);
    return;
  }
  // i16 -> Wide32: write sub_lo only (sub_hi left as caller had it,
  // matching INSERT_SUBREG semantics).  Arises post-RA when REG_SEQUENCE
  // is expanded into per-half COPY pseudos, then a parent-reg COPY of
  // a sub-reg-only def appears.
  if (!srcLo && dstLo && dstHi) {
    copyPhysReg(MBB, I, DL, dstLo, SrcReg, KillSrc,
                RenamableDest, RenamableSrc);
    return;
  }
  // Virtual-register caller: this happens when the inline spiller
  // (called from Basic regalloc) rewrites uses of a spilled vreg and
  // asks us to copy through A before its physreg has been assigned.
  // Emit a generic COPY pseudo and let the regalloc rewriter / a later
  // ExpandPostRA pass resolve it once both regs are physical.
  if (SrcReg.isVirtual() || DestReg.isVirtual()) {
    BuildMI(MBB, I, DL, get(TargetOpcode::COPY), DestReg)
        .addReg(SrcReg, getKillRegState(KillSrc));
    return;
  }
  const TargetRegisterInfo *TRI = MBB.getParent()->getSubtarget().getRegisterInfo();
  llvm::errs() << "W65816 copyPhysReg unhandled: src="
               << (SrcReg.isPhysical() ? TRI->getRegAsmName(SrcReg) : "<vreg>")
               << " dst="
               << (DestReg.isPhysical() ? TRI->getRegAsmName(DestReg) : "<vreg>")
               << " srcImg=" << srcImg << " dstImg=" << dstImg << "\n";
  llvm_unreachable("W65816: cross-class copyPhysReg not yet implemented");
}

// A STAfi for a spill.  The opcode carries Defs = [A] as an over-
// approximation (see its definition), but STAfi never changes A:
// eliminateFrameIndex moves a non-A source through A inside PHA / PLA
// whenever A is still read.  The allocator places spills without checking
// A's interference, so one can land after `$a = COPY $img0` with A live
// into the next block; with the implicit def in place, post-RA
// MachineCopyPropagation took the copy as overwritten and deleted it (a
// loop header then read whatever A last held).  A spill names no def of A.
MachineInstrBuilder W65816InstrInfo::spillSTAfi(MachineBasicBlock &MBB,
                                                MachineBasicBlock::iterator MI,
                                                const DebugLoc &DL) const {
  MachineInstrBuilder B = BuildMI(MBB, MI, DL, get(W65816::STAfi));
  MachineInstr *NewMI = B.getInstr();
  for (unsigned I = NewMI->getNumOperands(); I-- > 0;) {
    const MachineOperand &MO = NewMI->getOperand(I);
    if (MO.isReg() && MO.isImplicit() && MO.isDef() &&
        MO.getReg() == W65816::A)
      NewMI->removeOperand(I);
  }
  return B;
}

void W65816InstrInfo::storeRegToStackSlot(
    MachineBasicBlock &MBB, MachineBasicBlock::iterator MI, Register SrcReg,
    bool isKill, int FrameIdx, const TargetRegisterClass *RC, Register VReg,
    MachineInstr::MIFlag Flags) const {
  // STAfi gets eliminated by W65816RegisterInfo::eliminateFrameIndex into
  // a real STA d,S, moving a source other than A through A.
  DebugLoc DL = MI != MBB.end() ? MI->getDebugLoc() : DebugLoc();
  // Wide32 spill: two i16 stores, offsets 0 and 2 of the 4-byte slot,
  // each STAfi straight from its half (eliminateFrameIndex moves a non-A
  // half through A, keeping A when it is still read).  The allocator
  // spills a VIRTUAL Wide32 register through here too (the vregs
  // W65816LowerWide32 cannot split -- the pointer PHIs of a loop nest);
  // the old code took that for the unpaired-physreg case and stored the
  // low half only, so the reload brought back a pointer with whatever
  // bank its register pair last held: CoreMark's core_list_mergesort,
  // once its loop exits got blocks of their own, walked off the list.
  if (RC == &W65816::Wide32RegClass || RC == &W65816::Acc32RegClass ||
      RC == &W65816::AnyWide32RegClass) {
    if (SrcReg.isVirtual()) {
      spillSTAfi(MBB, MI, DL)
          .addReg(SrcReg, {}, llvm::sub_lo)
          .addFrameIndex(FrameIdx).addImm(0);
      spillSTAfi(MBB, MI, DL)
          .addReg(SrcReg, getKillRegState(isKill), llvm::sub_hi)
          .addFrameIndex(FrameIdx).addImm(2);
      return;
    }
    Register Lo = getRegisterInfo().getSubReg(SrcReg, llvm::sub_lo);
    Register Hi = getRegisterInfo().getSubReg(SrcReg, llvm::sub_hi);
    if (!Lo || !Hi) {
      // Regalloc occasionally hands us an UNPAIRED single i16 physreg for
      // a Wide32-class spill (only one half live at the spill point).
      // Store the lone half at offset 0; the reload mirrors this.
      spillSTAfi(MBB, MI, DL)
          .addReg(SrcReg, getKillRegState(isKill))
          .addFrameIndex(FrameIdx).addImm(0);
      return;
    }
    spillSTAfi(MBB, MI, DL)
        .addReg(Lo, getKillRegState(isKill))
        .addFrameIndex(FrameIdx).addImm(0);
    spillSTAfi(MBB, MI, DL)
        .addReg(Hi, getKillRegState(isKill))
        .addFrameIndex(FrameIdx).addImm(2);
    return;
  }
  // X / Y sources included: eliminateFrameIndex transfers them through A
  // (a TXA / TYA here clobbered A behind the allocator's back).
  spillSTAfi(MBB, MI, DL)
      .addReg(SrcReg, getKillRegState(isKill))
      .addFrameIndex(FrameIdx)
      .addImm(0);
}

void W65816InstrInfo::loadRegFromStackSlot(MachineBasicBlock &MBB,
                                           MachineBasicBlock::iterator MI,
                                           Register DestReg, int FrameIdx,
                                           const TargetRegisterClass *RC,
                                           Register VReg, unsigned SubReg,
                                           MachineInstr::MIFlag Flags) const {
  // LDAfi loads through A; eliminateFrameIndex adds the TAX / TAY / STA dp
  // for an X, Y or IMG destination.  (Before that existed, `$x = LDAfi`
  // printed as a bare `LDA d,S`: i64 subtract chains used stale X words.)
  DebugLoc DL = MI != MBB.end() ? MI->getDebugLoc() : DebugLoc();
  // Wide32 reload: two i16 loads, the high half first so an AX32 pair's
  // X load (through A) comes before A takes the low half.  A virtual
  // Wide32 register is reloaded by sub-register (see storeRegToStackSlot);
  // a physical half other than A is loaded through A by
  // eliminateFrameIndex, which keeps A when it is still read (an `lda d,s
  // ; tax` / `lda d,s ; sta dp` here clobbered it behind the allocator's
  // back).
  if (RC == &W65816::Wide32RegClass || RC == &W65816::Acc32RegClass ||
      RC == &W65816::AnyWide32RegClass) {
    if (DestReg.isVirtual()) {
      BuildMI(MBB, MI, DL, get(W65816::LDAfi))
          .addReg(DestReg, RegState::Define | RegState::Undef, llvm::sub_hi)
          .addFrameIndex(FrameIdx).addImm(2);
      BuildMI(MBB, MI, DL, get(W65816::LDAfi))
          .addReg(DestReg, RegState::Define, llvm::sub_lo)
          .addFrameIndex(FrameIdx).addImm(0);
      return;
    }
    Register Lo = getRegisterInfo().getSubReg(DestReg, llvm::sub_lo);
    Register Hi = getRegisterInfo().getSubReg(DestReg, llvm::sub_hi);
    if (!Lo || !Hi) {
      // Mirror of the unpaired-spill case in storeRegToStackSlot.
      BuildMI(MBB, MI, DL, get(W65816::LDAfi), DestReg)
          .addFrameIndex(FrameIdx).addImm(0);
      return;
    }
    BuildMI(MBB, MI, DL, get(W65816::LDAfi), Hi)
        .addFrameIndex(FrameIdx).addImm(2);
    BuildMI(MBB, MI, DL, get(W65816::LDAfi), Lo)
        .addFrameIndex(FrameIdx).addImm(0);
    return;
  }
  // Any destination class: eliminateFrameIndex loads A, X, Y or an IMG
  // word.
  BuildMI(MBB, MI, DL, get(W65816::LDAfi), DestReg)
      .addFrameIndex(FrameIdx)
      .addImm(0);
}

Register W65816InstrInfo::isLoadFromStackSlot(const MachineInstr &MI,
                                              int &FrameIndex) const {
  if (MI.getOpcode() != W65816::LDAfi)
    return 0;
  // memfi packs (FrameIndex, offset).  Treat only offset==0 as a true
  // stack-slot load — non-zero offset means we're addressing within
  // the slot (e.g. the high half of an i32 spill), which the generic
  // peephole/CSE machinery doesn't model.
  if (MI.getNumOperands() < 3 || !MI.getOperand(1).isFI() ||
      !MI.getOperand(2).isImm() || MI.getOperand(2).getImm() != 0)
    return 0;
  FrameIndex = MI.getOperand(1).getIndex();
  return MI.getOperand(0).getReg();
}

Register W65816InstrInfo::isStoreToStackSlot(const MachineInstr &MI,
                                             int &FrameIndex) const {
  if (MI.getOpcode() != W65816::STAfi)
    return 0;
  // STAfi: (ins Acc16:$src, memfi:$addr) — op0 is src reg, op1 is
  // FrameIndex, op2 is offset.
  if (MI.getNumOperands() < 3 || !MI.getOperand(1).isFI() ||
      !MI.getOperand(2).isImm() || MI.getOperand(2).getImm() != 0)
    return 0;
  FrameIndex = MI.getOperand(1).getIndex();
  return MI.getOperand(0).getReg();
}

bool W65816InstrInfo::isReMaterializableImpl(const MachineInstr &MI) const {
  // Only LDAfi is gated on this hook.  We declare it
  // isReMaterializable=1 in tablegen so the framework will *consider*
  // re-emitting it instead of spilling, then call back here to confirm.
  // The instruction is safely rematerializable iff it loads from a
  // *fixed* (immutable) frame index — i.e. an arg slot.  Loads from a
  // regular spill slot read a computed value that may not be available
  // at the rematerialization point.
  if (MI.getOpcode() != W65816::LDAfi)
    return TargetInstrInfo::isReMaterializableImpl(MI);

  // Operand 1 is the FrameIndex (operand 0 is the def).
  const MachineOperand &FIOp = MI.getOperand(1);
  if (!FIOp.isFI())
    return false;
  const MachineFrameInfo &MFI = MI.getMF()->getFrameInfo();
  return MFI.isFixedObjectIndex(FIOp.getIndex());
}

int W65816InstrInfo::getSPAdjust(const MachineInstr &MI) const {
  unsigned Opc = MI.getOpcode();
  // ADJCALLSTACKDOWN returns 0 (we don't pre-shift SP — PUSH16 does
  // it incrementally).  ADJCALLSTACKUP returns -N where N is the
  // first immediate (= total pushed bytes); this counterbalances
  // the +2 contributions accumulated from each PUSH16 so SPAdj
  // returns to 0 at the end of the call sequence.
  if (Opc == W65816::ADJCALLSTACKDOWN)
    return 0;
  if (Opc == W65816::ADJCALLSTACKUP) {
    // The immediate is the byte count.
    if (MI.getNumOperands() > 0 && MI.getOperand(0).isImm())
      return -static_cast<int>(MI.getOperand(0).getImm());
    return 0;
  }
  if (Opc == W65816::PUSH16 || Opc == W65816::PUSH16X)
    return 2;
  return TargetInstrInfo::getSPAdjust(MI);
}

// Conditional branch opcode predicate — derived from the shared
// invertCondOpcode helper so the two stay in lockstep.
static bool isCondBranch(unsigned Opc) {
  return W65816Helpers::invertCondOpcode(Opc) != 0;
}

// Unconditional direct-target branch predicate.  Excludes JMP_AbsInd
// (indirect) and JML_Long (different operand kind).
static bool isUncondDirectBranch(unsigned Opc) {
  return Opc == W65816::BRA || Opc == W65816::BRL ||
         Opc == W65816::JMP_Abs;
}

// invertCondOpcode lives in namespace W65816Helpers above.

MachineBasicBlock *
W65816InstrInfo::getBranchDestBlock(const MachineInstr &MI) const {
  // All our direct branches encode the target MBB in operand 0.
  if (MI.getNumOperands() < 1 || !MI.getOperand(0).isMBB())
    return nullptr;
  return MI.getOperand(0).getMBB();
}

bool W65816InstrInfo::analyzeBranch(MachineBasicBlock &MBB,
                                    MachineBasicBlock *&TBB,
                                    MachineBasicBlock *&FBB,
                                    SmallVectorImpl<MachineOperand> &Cond,
                                    bool AllowModify) const {
  TBB = nullptr;
  FBB = nullptr;
  Cond.clear();

  // We deliberately keep conditional branches (BEQ/BNE/etc.) opaque to
  // BranchFolder.  Their condition is encoded in the OPCODE and the
  // flag input is an implicit use of P set by a preceding CMP/etc.;
  // BranchFolder doesn't track that the CMP must stay adjacent, so
  // if it re-inserts the Bxx in a tail-merged block the flag input
  // becomes whatever earlier instruction last clobbered P.  Caught by
  // the softDouble dadd smoke (1.5 + 2.5 != 4.0) once we tried to make
  // conditional branches analyzable.
  //
  // What we DO analyze:
  //   * Empty terminator sequence (pure fall-through) — return
  //     analyzable with no targets so MachineBlockPlacement's assert
  //     about fall-through blocks is satisfied trivially.
  //   * Single unconditional direct branch (BRA / BRL / JMP_Abs) —
  //     return analyzable with TBB set, no Cond.  Safe to move because
  //     no flag dependency.
  // Everything else (Bxx in any position, indirect jumps, multiple
  // terminators, etc.) stays unanalyzable.
  MachineBasicBlock::iterator I = MBB.getFirstTerminator();
  while (I != MBB.end() && I->isDebugInstr())
    ++I;
  if (I == MBB.end())
    return false;  // No terminators: pure fall-through.

  unsigned FirstOpc = I->getOpcode();
  if (!isUncondDirectBranch(FirstOpc))
    return true;  // Conditional or unknown.  Stay opaque.

  // Single unconditional direct branch — analyzable.
  TBB = getBranchDestBlock(*I);
  if (!TBB)
    return true;
  auto Next = std::next(I);
  while (Next != MBB.end() && Next->isDebugInstr())
    ++Next;
  if (Next != MBB.end())
    return true;  // Extra terminators after unconditional.
  return false;
}

unsigned W65816InstrInfo::removeBranch(MachineBasicBlock &MBB,
                                       int *BytesRemoved) const {
  if (BytesRemoved)
    *BytesRemoved = 0;
  unsigned NumRemoved = 0;
  // Walk from the end, removing trailing direct branches.  Stop when
  // we hit a non-branch or a branch we can't analyze (e.g. JMP_AbsInd).
  while (!MBB.empty()) {
    auto It = std::prev(MBB.end());
    if (It->isDebugInstr()) {
      // Skip debug instructions but don't delete them.
      if (It == MBB.begin())
        break;
      --It;
    }
    unsigned Opc = It->getOpcode();
    if (!isCondBranch(Opc) && !isUncondDirectBranch(Opc))
      break;
    if (BytesRemoved)
      *BytesRemoved += getInstSizeInBytes(*It);
    It->eraseFromParent();
    ++NumRemoved;
  }
  return NumRemoved;
}

unsigned W65816InstrInfo::insertBranch(MachineBasicBlock &MBB,
                                       MachineBasicBlock *TBB,
                                       MachineBasicBlock *FBB,
                                       ArrayRef<MachineOperand> Cond,
                                       const DebugLoc &DL,
                                       int *BytesAdded) const {
  assert(TBB && "insertBranch requires a true target");
  assert((Cond.empty() || Cond.size() == 1) &&
         "W65816 branch conditions are single-operand (opcode)");

  if (BytesAdded)
    *BytesAdded = 0;
  unsigned NumAdded = 0;

  if (Cond.empty()) {
    // Unconditional branch.  Use BRA — W65816AsmBackend auto-relaxes
    // to BRL when the displacement exceeds an 8-bit signed offset.
    auto MI = BuildMI(&MBB, DL, get(W65816::BRA)).addMBB(TBB);
    if (BytesAdded)
      *BytesAdded += getInstSizeInBytes(*MI);
    return 1;
  }

  // Conditional branch using the opcode stored in Cond[0].
  unsigned CondOpc = Cond[0].getImm();
  auto MIc = BuildMI(&MBB, DL, get(CondOpc)).addMBB(TBB);
  if (BytesAdded)
    *BytesAdded += getInstSizeInBytes(*MIc);
  ++NumAdded;

  // If there's also a false target, emit an unconditional branch to it.
  if (FBB) {
    auto MIu = BuildMI(&MBB, DL, get(W65816::BRA)).addMBB(FBB);
    if (BytesAdded)
      *BytesAdded += getInstSizeInBytes(*MIu);
    ++NumAdded;
  }
  return NumAdded;
}

bool W65816InstrInfo::reverseBranchCondition(
    SmallVectorImpl<MachineOperand> &Cond) const {
  if (Cond.size() != 1)
    return true;
  unsigned Inverted = W65816Helpers::invertCondOpcode(Cond[0].getImm());
  if (!Inverted)
    return true;
  Cond[0].setImm(Inverted);
  return false;
}

unsigned W65816InstrInfo::getInstSizeInBytes(const MachineInstr &MI) const {
  // Meta-instructions emit nothing — PHI nodes get eliminated, COPY
  // gets lowered to TXA/TYA/TAY/TAX or LDA/STA, KILL/IMPLICIT_DEF/
  // BUNDLE/CFI_INSTRUCTION/DBG_VALUE leave no bytes.  For COPY we
  // could be more precise (1 or 2 bytes depending on transfer) but
  // nothing here decides a branch length (the assembler does), so an
  // estimate is enough.
  if (MI.isMetaInstruction()) return 0;

  unsigned Opc = MI.getOpcode();

  // ADJCALLSTACKDOWN / ADJCALLSTACKUP get expanded to PLA loops or
  // TSC/CLC/ADC/TCS bracket; estimate ~8 bytes worst case.
  if (Opc == W65816::ADJCALLSTACKDOWN || Opc == W65816::ADJCALLSTACKUP)
    return 8;

  // Pseudo expansions handled by AsmPrinter that emit multiple
  // bytes need explicit estimates.  Rough byte counts below mirror
  // each pseudo's expansion in W65816AsmPrinter::emitInstruction.
  switch (Opc) {
  // i8 immediate ops wrap with SEP/REP: SEP(2) + op(2) + REP(2) = 6.
  case W65816::LDAi8imm:
  case W65816::ADCi8imm:
  case W65816::SBCi8imm:
  case W65816::ANDi8imm:
  case W65816::ORAi8imm:
  case W65816::EORi8imm:
  case W65816::CMPi8imm:
    return 6 + (Opc == W65816::ADCi8imm || Opc == W65816::SBCi8imm ? 1 : 0);
  // i8 abs load wraps: SEP(2) + LDA_Abs(3) + REP(2) = 7.
  case W65816::LDA8abs:
    return 7;
  // i8 abs store wraps: SEP(2) + STA_Abs(3) + REP(2) = 7.
  case W65816::STA8abs:
    return 7;
  // STA8fi: SEP(2) + STA d,S(2) + REP(2) = 6 (PEI expansion).
  case W65816::STA8fi:
    return 6;
  // i16 ADC/SBC pseudos prepend CLC/SEC: 1 + 3 = 4 bytes.
  case W65816::ADCi16imm:
  case W65816::SBCi16imm:
  case W65816::ADCabs:
  case W65816::SBCabs:
    return 4;
  // EORVS: BVC + EOR #imm = 2 + 3 = 5.
  case W65816::EORVS:
    return 5;
  // ADDframe: TSC + CLC + ADC #imm = 1 + 1 + 3 = 5.
  case W65816::ADDframe:
    return 5;
  // ALLOCAfi: STA dp + TSC + SEC + SBC dp + TCS + INC A = 2+1+1+2+1+1 = 8.
  case W65816::ALLOCAfi:
    return 8;
  // BRINDpseudo: PEI dp + RTS = 2 + 1.
  case W65816::BRINDpseudo:
    return 3;
  // PUSH16 / PUSH16X: PHA / PHX = 1 byte.
  case W65816::PUSH16:
  case W65816::PUSH16X:
  case W65816::GETSP:
  case W65816::SETSP:
    return 1;
  // JSLpseudo: jsl is 4 bytes.
  case W65816::JSLpseudo:
  case W65816::JSLpseudo32:
  case W65816::JSLlight:
  case W65816::JSLlight32:
    return 4;
  // LDAi16imm_bank: `lda $BE` (2), `lda #^sym` for a far global (3), or
  // for an external-weak symbol `lda #sym ; beq L ; lda $BE` (3 + 2 + 2).
  case W65816::LDAi16imm_bank:
    if (W65816Helpers::isFarGlobalOperand(MI.getOperand(1)))
      return 3;
    return MI.getOperand(1).isGlobal() &&
                   MI.getOperand(1).getGlobal()->hasExternalWeakLinkage()
               ? 7
               : 2;
  default:
    break;
  }

  // Real (non-pseudo) instruction: tablegen-defined Size.
  unsigned Size = MI.getDesc().getSize();
  if (Size != 0) return Size;

  // Fallback for any pseudo we forgot to enumerate: 4 bytes is a
  // pessimistic-but-safe upper bound on most W65816 instructions.
  return 4;
}
