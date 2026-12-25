//===-- W65816FarPtrStageReuse.cpp - Drop redundant $E0..$E3 staging ------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Pre-emit pass (runs last).  Every far-pointer access built by the
// LDAptr32 / STAptr32 / STBptr32 inserters (W65816ISelLowering.cpp) stages
// the pointer into DP $E0 (low word) and $E2 (bank word) and then goes
// through [$E0],Y.  The inserter stages before EVERY access: its own
// staging CSE is pre-RA and per basic block, so it cannot see through the
// little diamonds an unrolled loop is full of, and it has to treat every
// frame-index ALU pseudo as clobbering $E2 because it cannot know yet
// whether the frame will be far (FrameLowering decides that in the
// prologue).  After RA the staging also routes through X and a fresh stack
// temporary:
//
//   LDA_DP lo ; TAX ; LDA_DP bank ; STA_StackRel t ; TXA ; STA_DP $E0 ;
//   LDA_StackRel t ; STA_DP $E2
//
// Once the frame is final every instruction is concrete, so this pass can
// track what $E0/$E2 hold across the whole function and:
//   1. delete stores that write the value already there (the whole point),
//   2. delete loads/transfers that re-load a value the register already
//      holds, when N/Z are not read before being set again,
//   3. delete loads/transfers whose result is dead (same N/Z condition),
//   4. delete frame stores whose value is never read (liveness over the
//      frame's bytes) -- only when the stack pointer is tracked everywhere,
//      and only to spill slots when a stack address escapes (TSC/TSX used
//      for anything but SP arithmetic), and
//   5. delete IMG direct-page stores ($C0..$DF) the same way.
// Rounds repeat until nothing changes, since each step exposes the next
// (a deleted staging leaves the value spill/reload around it adjacent).
//
// Before the rounds, a loop that walks pointers through memory gets them
// standing still, with Y as their common offset; see indexWalks.
//
// Measured on the C version of Space Taxi's sprite marshal (83 far
// accesses through one struct pointer): 4183 -> 1603 cycles per call.
// Regression test: test/CodeGen/W65816/far-ptr-stage-reuse.mir.
//
// Soundness notes:
//   * Values are symbols.  A symbol created at an instruction names the
//     content it loaded; facts are intersected at control-flow joins, and
//     every cycle through that instruction has an entry edge on which the
//     symbol does not exist yet, so a symbol never survives into its own
//     next execution.
//   * C objects never live in the direct page, so a store through a
//     pointer ([dp],Y, (dp),Y, (sr,S),Y, absolute, long) does not touch DP
//     facts.  It does forget stack-slot facts.
//   * Direct-page-indexed stores forget every DP fact; calls, inline asm,
//     TCD/PLD, block moves and anything unmodelled forget everything.
//   * STA_DP carries no implicit use of A in this backend's MIR and the
//     block live-in lists are stale by now, so register effects and
//     liveness come from this file's own per-opcode model.
//
// Kill switch: W65816_DISABLE_FARPTR_REUSE=1.
//
//===----------------------------------------------------------------------===//

#include "W65816.h"
#include "W65816InstrInfo.h"
#include "W65816MachineFunctionInfo.h"
#include "W65816Subtarget.h"
#include "llvm/ADT/BitVector.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/PostOrderIterator.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/Support/Debug.h"

#include <map>

using namespace llvm;

#define DEBUG_TYPE "w65816-farptr-reuse"

namespace {

// Symbolic value id; 0 means unknown.
using SymId = unsigned;

// Register width from the M / X status bits.
enum Width : int8_t { WUnknown = -1, W8 = 0, W16 = 1 };

// The scratch words the far-pointer staging writes.
constexpr unsigned StageLo = 0xE0;
constexpr unsigned StageBank = 0xE2;

// The far frames' pointer (W65816RegisterInfo's expandFarFI).
constexpr unsigned FrameDP = 0xF6;

// The IMG direct-page words ($C0..$CE, then $D0..$DE: one run of memory).
constexpr unsigned ImgLow = 0xC0;
constexpr unsigned ImgHigh = 0xDE;

// Liveness bit set: 1 A, 2 X, 4 Y, 8 N/Z.
constexpr unsigned LiveAll = 15;

// RTL / RTS: a return whose implicit uses are exactly what the caller reads.
static bool isPlainReturn(const MachineInstr &MI) {
  return MI.getOpcode() == W65816::RTL || MI.getOpcode() == W65816::RTS;
}

// Dataflow state carried across blocks: the three registers, DP word facts,
// the M / X widths and, where the stack pointer is tracked through the whole
// function (trackStack), stack-slot facts.
struct FlowState {
  bool Top = true;          // not reached yet
  SymId A = 0, X = 0, Y = 0;
  std::map<unsigned, SymId> DP;
  std::map<int, SymId> SR;
  Width M = WUnknown, XW = WUnknown;

  bool operator==(const FlowState &O) const {
    return Top == O.Top && A == O.A && X == O.X && Y == O.Y && DP == O.DP && SR == O.SR &&
           M == O.M && XW == O.XW;
  }
  bool operator!=(const FlowState &O) const { return !(*this == O); }
};

// A stack push remembered inside a block, so PLA / PLX / PLY / PLP can
// restore what PHA / PHX / PHY / PHP saved.
struct Push {
  char Kind;      // 'A', 'X', 'Y', 'P' or '?'
  SymId Sym;
  Width W, XWSaved;
  int Bytes;
};

// Per-block walking context.
struct BlockCtx {
  std::map<int, SymId> SR;     // word facts keyed by normalised offset
  bool SPKnown = true;
  int SP = 0;                  // bytes pushed since the block began
  SmallVector<Push, 8> Pushes;
  bool ASP = false;            // A holds SP-derived value: base - ASPDelta
  int ASPDelta = 0;
  int8_t Carry = -1;           // -1 unknown, 0 clear, 1 set
};

// Register / flag effects of one instruction, for liveness.
struct Effects {
  bool UseA = false, UseX = false, UseY = false, UseNZ = false;
  bool DefA = false, DefX = false, DefY = false, DefNZ = false;
};

class W65816FarPtrStageReuse : public MachineFunctionPass {
public:
  static char ID;
  W65816FarPtrStageReuse() : MachineFunctionPass(ID) {}
  bool runOnMachineFunction(MachineFunction &MF) override;
  StringRef getPassName() const override {
    return "W65816 far-pointer staging reuse";
  }
  void getAnalysisUsage(AnalysisUsage &AU) const override {
    MachineFunctionPass::getAnalysisUsage(AU);
  }

private:
  const W65816InstrInfo *TII = nullptr;
  MachineFunction *MF = nullptr;

  // Symbol allocation, deterministic per (instruction, slot) so the
  // fixed-point iteration converges.
  DenseMap<std::pair<const MachineInstr *, unsigned>, SymId> FreshSyms;
  DenseMap<unsigned, SymId> ConstSyms;
  SymId NextSym = 1;

  // Results of the final marking walk.
  SmallPtrSet<MachineInstr *, 32> RedundantStores;
  SmallPtrSet<MachineInstr *, 32> RedundantLoads;
  // [$E0],Y accesses whose pointer also sits, word for word, in an IMG
  // direct-page pair: the pair's low address.
  DenseMap<MachineInstr *, unsigned> Redirects;
  // M and X widths in force at each instruction (from the marking walk).
  DenseMap<const MachineInstr *, std::pair<Width, Width>> ModeAt;
  Width modeM(const MachineInstr &MI) const {
    auto It = ModeAt.find(&MI);
    return It != ModeAt.end() ? It->second.first : WUnknown;
  }
  Width modeX(const MachineInstr &MI) const {
    auto It = ModeAt.find(&MI);
    return It != ModeAt.end() ? It->second.second : WUnknown;
  }

  SymId fresh(const MachineInstr &MI, unsigned Slot);
  SymId constant(unsigned V);
  StringRef name(const MachineInstr &MI) const {
    return TII->getName(MI.getOpcode());
  }

  bool runRound();
  void analyse();
  void transfer(MachineInstr &MI, FlowState &S, BlockCtx &C, bool Mark);
  Effects effects(const MachineInstr &MI, Width M) const;
  // Registers A, X, Y and the N/Z flags live out of each block, from a
  // backward dataflow over this file's own effects model.
  DenseMap<const MachineBasicBlock *, unsigned> LiveOut;
  static unsigned uses(const Effects &E) {
    return (E.UseA ? 1u : 0u) | (E.UseX ? 2u : 0u) | (E.UseY ? 4u : 0u) |
           (E.UseNZ ? 8u : 0u);
  }
  static unsigned defs(const Effects &E) {
    return (E.DefA ? 1u : 0u) | (E.DefX ? 2u : 0u) | (E.DefY ? 4u : 0u) |
           (E.DefNZ ? 8u : 0u);
  }
  void computeLiveness();
  void keepAlive(MachineInstr &Load, Register Reg);
  bool deleteDead();
  // The stack pointer at every block's entry (bytes pushed since the
  // function's; branch folding may leave a call's `tsc ; clc ; adc #n` in
  // several blocks and their common `tcs` in the next), the accesses' normalised offsets and which frame bytes no
  // pointer reaches.  False: not tracked, and none of it is to be used.
  bool trackStack();
  bool StackKnown = false;
  bool Escapes = false;                   // a stack address is formed
  int FrameLow = 0;                       // the frame's bytes: FrameLow..0
  BitVector Private;                      // by offset - FrameLow
  struct StackIn {
    int SP = 0;           // where SPKnown
    bool SPKnown = true;  // false: the paths in differ, until a TCS from A
    bool ASP = false;     // A holds S as it was ASPDelta bytes down
    int ASPDelta = 0;
    bool operator==(const StackIn &O) const {
      return SPKnown == O.SPKnown && (!SPKnown || SP == O.SP) &&
             ASP == O.ASP && (!ASP || ASPDelta == O.ASPDelta);
    }
  };
  DenseMap<MachineBasicBlock *, StackIn> EntrySP;
  bool trackStackOnce(bool &Again);
  DenseMap<MachineInstr *, int> KeyAt;    // per stack-relative access
  DenseMap<MachineInstr *, std::pair<int, int>> PullAt;  // first byte, count
  bool isPrivate(int K) const {
    if (!StackKnown)
      return false;
    if (K > 0)
      return !Escapes;  // the incoming arguments
    return K >= FrameLow && Private[K - FrameLow];
  }
  bool deleteDeadStackStores();
  bool deleteDeadImgStores();
  enum DPOperand { DPNone, DPBytes, DPAny };
  DPOperand dpOperand(const MachineInstr &MI, int64_t &First,
                      int64_t &Len) const;
  bool redirectToHomes();
  unsigned stageReads(const MachineInstr &MI) const;
  unsigned stageDefs(const MachineInstr &MI) const;
  bool foldEmptyFlagSaves();
  bool carryDeadFrom(MachineBasicBlock &Start,
                     MachineBasicBlock::iterator From) const;
  bool foldSavedCompare();
  // The constant Y holds on entry to a block.
  DenseMap<const MachineBasicBlock *, unsigned> EntryY;
  unsigned liveBefore(MachineBasicBlock &MBB,
                      MachineBasicBlock::iterator At) const;
  bool imgWordRead(MachineBasicBlock &From, int64_t At) const;
  bool indexWalk(MachineBasicBlock &Loop);
  bool indexWalks();
  bool dropFlagTransfers();
};

} // namespace

char W65816FarPtrStageReuse::ID = 0;

INITIALIZE_PASS(W65816FarPtrStageReuse, DEBUG_TYPE,
                "W65816 far-pointer staging reuse", false, false)

// ---------------------------------------------------------------------------
// Opcode classification.  The backend's opcode names are systematic:
// <MNEMONIC>_<MODE> for real instructions, lower-case suffixes for the few
// pseudos that survive to pre-emit.

static bool endsWithAny(StringRef N, std::initializer_list<StringRef> L) {
  for (StringRef S : L)
    if (N.ends_with(S))
      return true;
  return false;
}

static bool startsWithAny(StringRef N, std::initializer_list<StringRef> L) {
  for (StringRef S : L)
    if (N.starts_with(S))
      return true;
  return false;
}

// Direct-page address or stack-relative offset operand.
static bool firstImm(const MachineInstr &MI, int64_t &V) {
  for (const MachineOperand &MO : MI.operands()) {
    if (MO.isImm()) {
      V = MO.getImm();
      return true;
    }
  }
  return false;
}

static bool isDPDirect(StringRef N) {
  return N.ends_with("_DP") && !N.starts_with("PEI");
}
static bool isDPIndexed(StringRef N) { return endsWithAny(N, {"_DPX", "_DPY"}); }
static bool isStackRel(StringRef N) { return N.ends_with("_StackRel"); }

// Stores and read-modify-writes, by name.  "STP" (stop the CPU) is not one.
static bool isStoreName(StringRef N) {
  if (N == "STP")
    return false;
  return startsWithAny(N, {"STA", "STX", "STY", "STZ", "STB"});
}
static bool isRMWName(StringRef N) {
  if (endsWithAny(N, {"_A"}))
    return false;
  return startsWithAny(N, {"INC_", "DEC_", "ASL_", "LSR_", "ROL_", "ROR_",
                           "TSB_", "TRB_"});
}

static bool isNZBranch(StringRef N) {
  return N == "BEQ" || N == "BNE" || N == "BMI" || N == "BPL";
}

// Loads, ALU operations and compares only ever read memory.  Several of
// them (ADC_Imm16, SBC_Imm16, LDA_DP, ...) carry TableGen's default
// mayStore, which must not make the model forget every DP fact: a pointer
// bump (CLC ; ADC #n) would then end all reuse in the loop around it.
static bool isReadOnlyName(StringRef N) {
  return startsWithAny(N, {"LDA", "LDX", "LDY", "ADC", "SBC", "AND", "ORA",
                           "EOR", "CMP", "CPX", "CPY", "BIT"});
}

// Pointer, absolute and long addressing: the target is never the DP page.
static bool isThroughPointer(StringRef N) {
  return N.contains("_DPInd") || N.contains("StackRelIndY") ||
         N.contains("_Abs") || N.contains("_Long") || N.contains("abs") ||
         N.contains("long") || N.contains("ptr");
}

// Instruction families the value model understands.  Anything else makes
// the model forget everything.
static bool isKnownFamily(StringRef N) {
  return isStoreName(N) || isRMWName(N) || isNZBranch(N) ||
         startsWithAny(N, {"LDA", "LDX", "LDY", "ADC", "SBC", "AND", "ORA",
                           "EOR", "CMP", "CPX", "CPY", "BIT", "ASL_A", "LSR_A",
                           "ROL_A", "ROR_A", "ASLA", "LSRA", "ASRA", "INA",
                           "DEA", "INX", "DEX", "INY", "DEY", "XBA", "NEG",
                           "SHL", "SRL", "SRA", "BRA", "BRL", "BCC", "BCS",
                           "BVC", "BVS", "JMP_Abs", "JML_Long", "NOP", "CLI",
                           "SEI", "CLD", "SED", "CLV", "MVN", "MVP"});
}

static bool changesA(StringRef N) {
  return startsWithAny(N, {"LDA", "ADC", "SBC", "AND", "ORA", "EOR", "ASL_A",
                           "LSR_A", "ROL_A", "ROR_A", "ASLA", "LSRA", "ASRA",
                           "INA", "DEA", "XBA", "NEG", "SHL", "SRL", "SRA",
                           "MVN", "MVP"});
}
static bool changesX(StringRef N) {
  return startsWithAny(N, {"LDX", "INX", "DEX", "MVN", "MVP"});
}
static bool changesY(StringRef N) {
  return startsWithAny(N, {"LDY", "INY", "DEY", "MVN", "MVP"});
}
static bool changesCarry(StringRef N) {
  return startsWithAny(N, {"ADC", "SBC", "ASL", "LSR", "ROL", "ROR", "CMP",
                           "CPX", "CPY", "ASLA", "LSRA", "ASRA", "NEG", "SHL",
                           "SRL", "SRA"});
}

Effects W65816FarPtrStageReuse::effects(const MachineInstr &MI,
                                         Width M) const {
  Effects E;
  StringRef N = name(MI);
  if (MI.isCall()) {
    E.UseA = E.UseX = E.UseY = true;
    E.DefA = E.DefX = E.DefY = E.DefNZ = true;
    return E;
  }
  if (MI.isReturn()) {
    if (isPlainReturn(MI)) {
      // The return-value registers are its implicit uses (A, A:X, A:X:Y);
      // the caller reads nothing else, flags included.
      E.UseA = MI.readsRegister(W65816::A, nullptr);
      E.UseX = MI.readsRegister(W65816::X, nullptr);
      E.UseY = MI.readsRegister(W65816::Y, nullptr);
      return E;
    }
    E.UseA = E.UseX = E.UseY = E.UseNZ = true;
    return E;
  }
  // Operand-level uses always count; operand defs never make a register
  // dead (they may be partial), except through the tables below.
  E.UseA |= MI.readsRegister(W65816::A, nullptr);
  E.UseX |= MI.readsRegister(W65816::X, nullptr);
  E.UseY |= MI.readsRegister(W65816::Y, nullptr);

  bool Known = true;
  if (N == "ADJCALLSTACKDOWN" || N == "ADJCALLSTACKUP")
    return E;  // left in place only when there is nothing to pop: a no-op
  // Full definitions (these do not read the register).
  if (N == "ALLOCAfi" || N == "GETSP" || N == "SETSP") {
    Known = false;
  } else if (startsWithAny(N, {"LDA_", "LDAi16imm", "LDAi8imm", "LDAabs", "LDA8",
                        "LDAptr", "PLA", "TXA", "TYA", "TDC", "TSC"})) {
    // An 8-bit load or transfer keeps A's high byte: not a full def.
    if (M == W16 && !N.starts_with("LDA8") && !N.starts_with("LDAi8imm"))
      E.DefA = true;
    else
      E.UseA = true;
  } else if (startsWithAny(N, {"LDX", "PLX", "TAX", "TYX", "TSX"})) {
    E.DefX = true;
  } else if (startsWithAny(N, {"LDY", "PLY", "TAY", "TXY"})) {
    E.DefY = true;
  } else if (startsWithAny(N, {"ADC", "SBC", "AND", "ORA", "EOR", "ASL_A",
                               "LSR_A", "ROL_A", "ROR_A", "ASLA", "LSRA",
                               "ASRA", "INA", "DEA", "XBA", "NEG", "SHL",
                               "SRL", "SRA", "ADD", "SUB"})) {
    E.UseA = true;
  } else if (N == "PUSH16X") {
    E.UseX = true;
  } else if (startsWithAny(N, {"CMP", "BIT", "TSB", "TRB", "PHA", "TCD",
                               "TCS", "PUSH16"})) {
    E.UseA = true;
  } else if (startsWithAny(N, {"INX", "DEX", "CPX", "PHX", "TXS"})) {
    E.UseX = true;
  } else if (startsWithAny(N, {"INY", "DEY", "CPY", "PHY"})) {
    E.UseY = true;
  } else if (isStoreName(N) || isRMWName(N) || isNZBranch(N) ||
             startsWithAny(N, {"PHP", "PLP", "PHB", "PHD", "PHK", "PLB", "PLD",
                               "PEA", "PEI", "PER", "REP", "SEP", "CLC", "SEC",
                               "CLI", "SEI", "CLD", "SED", "CLV", "NOP", "BRA",
                               "BRL", "BCC", "BCS", "BVC", "BVS", "JMP", "JML"})) {
    // Handled below or no register effect.
  } else {
    Known = false;
  }
  // Transfers read their source.
  if (startsWithAny(N, {"TAX", "TAY", "TCD", "TCS"}))
    E.UseA = true;
  if (startsWithAny(N, {"TXA", "TXY", "TXS"}))
    E.UseX = true;
  if (startsWithAny(N, {"TYA", "TYX"}))
    E.UseY = true;
  // Stores read their register.
  if (N.starts_with("STA") || N.starts_with("STB"))
    E.UseA = true;
  if (N.starts_with("STX"))
    E.UseX = true;
  if (N.starts_with("STY"))
    E.UseY = true;
  // Indexed addressing reads the index register.
  if (endsWithAny(N, {"_AbsX", "_DPX", "_LongX", "_DPIndX", "absX", "AbsIndX"}))
    E.UseX = true;
  if (endsWithAny(N, {"_AbsY", "_DPIndY", "_DPIndLongY", "_StackRelIndY",
                      "_DPY", "_indY"}))
    E.UseY = true;
  if (N == "MVN" || N == "MVP") {
    E.UseA = E.UseX = E.UseY = true;
    E.DefA = E.DefX = E.DefY = false;
  }
  // N/Z.  The i32 carry / borrow pseudos branch on Z (bne inside) or, the
  // _CSET / _CCLR ones, on C.
  bool CarryPseudo = startsWithAny(N, {"INC_HI_IF_", "DEC_HI_IF_"});
  if (isNZBranch(N) || N == "PHP" || CarryPseudo)
    E.UseNZ = true;
  // EORVS leaves the flags alone where V is clear.
  if (N.starts_with("SELECT") || N == "EORVS")
    E.UseNZ = true;
  bool SetsNZ =
      startsWithAny(N, {"LDA", "LDX", "LDY", "PLA", "PLX", "PLY", "PLP", "TAX",
                        "TAY", "TXA", "TYA", "TXY", "TYX", "TSC", "TDC", "TSX",
                        "TCD", "ADC", "SBC", "AND", "ORA", "EOR", "CMP", "CPX",
                        "CPY", "ASL", "LSR", "ROL", "ROR", "INC", "DEC", "INA",
                        "DEA", "INX", "DEX", "INY", "DEY", "XBA", "NEG", "SHL",
                        "SRL", "SRA", "ADD", "SUB"}) ||
      (N.starts_with("BIT") && N != "BIT_Imm16" && N != "BIT_Imm8");
  if (CarryPseudo)
    SetsNZ = false;  // conditional: may leave the flags alone
  if (SetsNZ)
    E.DefNZ = true;
  if (!Known) {
    // Unmodelled: assume it reads everything and defines nothing.
    E.UseA = E.UseX = E.UseY = E.UseNZ = true;
    E.DefA = E.DefX = E.DefY = E.DefNZ = false;
  }
  return E;
}

// ---------------------------------------------------------------------------

SymId W65816FarPtrStageReuse::fresh(const MachineInstr &MI, unsigned Slot) {
  auto Key = std::make_pair(&MI, Slot);
  auto It = FreshSyms.find(Key);
  if (It != FreshSyms.end())
    return It->second;
  SymId S = NextSym++;
  FreshSyms[Key] = S;
  return S;
}

SymId W65816FarPtrStageReuse::constant(unsigned V) {
  V &= 0xFFFF;
  auto It = ConstSyms.find(V);
  if (It != ConstSyms.end())
    return It->second;
  SymId S = NextSym++;
  ConstSyms[V] = S;
  return S;
}

static void killDPWord(FlowState &S, int64_t D) {
  S.DP.erase((unsigned)(D - 1));
  S.DP.erase((unsigned)D);
  S.DP.erase((unsigned)(D + 1));
}

static void killSRWord(BlockCtx &C, int K) {
  C.SR.erase(K - 1);
  C.SR.erase(K);
  C.SR.erase(K + 1);
}

// Forget everything a call, inline asm or unmodelled side effect could
// have changed.
static void forgetAll(FlowState &S, BlockCtx &C) {
  S.A = S.X = S.Y = 0;
  S.DP.clear();
  C.SR.clear();
  C.ASP = false;
  C.Carry = -1;
}

void W65816FarPtrStageReuse::transfer(MachineInstr &MI, FlowState &S,
                                      BlockCtx &C, bool Mark) {
  if (MI.isMetaInstruction() || MI.isDebugInstr())
    return;
  if (Mark)
    ModeAt[&MI] = {S.M, S.XW};
  StringRef N = name(MI);
  int64_t Imm = 0;
  bool HasImm = firstImm(MI, Imm);

  if (MI.isInlineAsm()) {
    forgetAll(S, C);
    S.M = S.XW = WUnknown;
    C.SPKnown = false;
    C.Pushes.clear();
    return;
  }
  if (MI.isCall()) {
    forgetAll(S, C);
    S.M = S.XW = W16;  // the w65816 ABI returns with M = X = 16
    return;
  }

  // Register widths.
  if (N == "REP" || N == "SEP") {
    bool Set = N == "SEP";
    if (HasImm) {
      if (Imm & 0x20)
        S.M = Set ? W8 : W16;
      if (Imm & 0x10) {
        S.XW = Set ? W8 : W16;
        if (Set)
          S.X = S.Y = 0;  // X = 8 zeroes the index high bytes
      }
      if (Imm & 0x01)
        C.Carry = Set ? 1 : 0;
    } else {
      S.M = S.XW = WUnknown;
      C.Carry = -1;
    }
    return;
  }
  if (N == "CLC") {
    C.Carry = 0;
    return;
  }
  if (N == "SEC") {
    C.Carry = 1;
    return;
  }

  // Stack pushes and pulls.
  auto push = [&](char Kind, SymId Sym, int Bytes) {
    if (Bytes <= 0) {
      C.SPKnown = false;
      C.Pushes.clear();
      return;
    }
    C.Pushes.push_back({Kind, Sym, S.M, S.XW, Bytes});
    C.SP += Bytes;
    for (int B = 0; B < Bytes; ++B)
      killSRWord(C, 1 - C.SP + B);
  };
  auto pull = [&](char Kind, int Bytes, SymId &Out) {
    Out = 0;
    if (Bytes <= 0) {
      C.SPKnown = false;
      C.Pushes.clear();
      return;
    }
    if (!C.Pushes.empty()) {
      Push P = C.Pushes.pop_back_val();
      if (P.Kind == Kind && P.Bytes == Bytes)
        Out = P.Sym;
    }
    C.SP -= Bytes;
  };
  auto widthBytes = [](Width W) { return W == W16 ? 2 : W == W8 ? 1 : 0; };
  if (N == "PHP") {
    C.Pushes.push_back({'P', 0, S.M, S.XW, 1});
    C.SP += 1;
    killSRWord(C, 1 - C.SP);
    return;
  }
  if (N == "PLP") {
    if (!C.Pushes.empty() && C.Pushes.back().Kind == 'P') {
      S.M = C.Pushes.back().W;
      S.XW = C.Pushes.back().XWSaved;
      C.Pushes.pop_back();
    } else {
      S.M = S.XW = WUnknown;
      C.Pushes.clear();
    }
    C.SP -= 1;
    C.Carry = -1;
    return;
  }
  if (N == "PHA") {
    push('A', S.M == W16 ? S.A : 0, widthBytes(S.M));
    return;
  }
  if (N == "PHX") {
    push('X', S.X, widthBytes(S.XW));
    return;
  }
  if (N == "PHY") {
    push('Y', S.Y, widthBytes(S.XW));
    return;
  }
  if (N == "PHB" || N == "PHK") {
    push('?', 0, 1);
    return;
  }
  if (N == "PHD" || N == "PEA" || N == "PEI_DP" || N == "PER" ||
      N == "PUSH16" || N == "PUSH16X") {
    push('?', 0, 2);
    return;
  }
  if (N == "PLA") {
    SymId V;
    pull('A', widthBytes(S.M), V);
    S.A = S.M == W16 ? V : 0;
    C.ASP = false;
    C.Carry = -1;
    return;
  }
  if (N == "PLX" || N == "PLY") {
    SymId V;
    pull(N == "PLX" ? 'X' : 'Y', widthBytes(S.XW), V);
    (N == "PLX" ? S.X : S.Y) = V;
    return;
  }
  if (N == "PLB") {
    SymId V;
    pull('?', 1, V);
    return;
  }
  if (N == "PLD") {
    SymId V;
    pull('?', 2, V);
    S.DP.clear();  // the direct page moved
    return;
  }

  // Stack pointer arithmetic: TSC ; CLC ; ADC #k ; TCS and friends.
  if (N == "TSC") {
    S.A = 0;
    C.ASP = C.SPKnown;
    C.ASPDelta = C.SP;
    return;
  }
  if ((N == "ADC_Imm16" && C.Carry == 0) || N == "ADCi16imm") {
    if (C.ASP && HasImm) {
      C.ASPDelta -= (int)Imm;
      S.A = 0;
      C.Carry = -1;
      return;
    }
  }
  if ((N == "SBC_Imm16" && C.Carry == 1) || N == "SBCi16imm") {
    if (C.ASP && HasImm) {
      C.ASPDelta += (int)Imm;
      S.A = 0;
      C.Carry = -1;
      return;
    }
  }
  if (N == "TCS") {
    if (C.ASP) {
      C.SP = C.ASPDelta;  // same base, so normalised SR keys stay valid
      if (StackKnown)
        C.SPKnown = true;
    } else {
      C.SPKnown = false;
      C.SR.clear();
      C.Pushes.clear();
    }
    return;
  }
  if (N == "TXS") {
    C.SPKnown = false;
    C.SR.clear();
    C.Pushes.clear();
    return;
  }
  if (N == "TCD") {
    S.DP.clear();
    return;
  }

  // Loads and transfers that the value tracking follows.
  auto setA = [&](SymId V) {
    S.A = V;
    C.ASP = false;
  };
  if (N == "LDA_DP" && HasImm) {
    if (S.M == W16) {
      auto It = S.DP.find((unsigned)Imm);
      SymId V = It != S.DP.end() ? It->second : 0;
      if (!V) {
        V = fresh(MI, 0);
        S.DP[(unsigned)Imm] = V;
      }
      if (Mark && S.A == V)
        RedundantLoads.insert(&MI);
      setA(V);
    } else {
      setA(0);
    }
    return;
  }
  if (N == "LDA_StackRel" && HasImm) {
    if (S.M == W16 && C.SPKnown) {
      int K = (int)Imm - C.SP;
      auto It = C.SR.find(K);
      SymId V = It != C.SR.end() ? It->second : 0;
      if (!V) {
        V = fresh(MI, 1);
        C.SR[K] = V;
      }
      if (Mark && S.A == V)
        RedundantLoads.insert(&MI);
      setA(V);
    } else {
      setA(0);
    }
    return;
  }
  if (N == "LDA_Imm16" || N == "LDAi16imm") {
    int64_t V = 0;
    bool Got = false;
    for (const MachineOperand &MO : MI.operands())
      if (MO.isImm()) {
        V = MO.getImm();
        Got = true;
        break;
      }
    SymId Sym = (S.M == W16 && Got) ? constant((unsigned)V) : 0;
    if (Mark && Sym && S.A == Sym)
      RedundantLoads.insert(&MI);
    setA(Sym);
    return;
  }
  if ((N == "LDX_DP" || N == "LDY_DP") && HasImm) {
    SymId &R = N == "LDX_DP" ? S.X : S.Y;
    if (S.XW == W16) {
      auto It = S.DP.find((unsigned)Imm);
      SymId V = It != S.DP.end() ? It->second : 0;
      if (!V) {
        V = fresh(MI, 0);
        S.DP[(unsigned)Imm] = V;
      }
      if (Mark && R == V)
        RedundantLoads.insert(&MI);
      R = V;
    } else {
      R = 0;
    }
    return;
  }
  if (N == "LDX_Imm16" || N == "LDXi16imm" || N == "LDY_Imm16") {
    SymId &R = N == "LDY_Imm16" ? S.Y : S.X;
    SymId Sym = (S.XW == W16 && HasImm) ? constant((unsigned)Imm) : 0;
    if (Mark && Sym && R == Sym)
      RedundantLoads.insert(&MI);
    R = Sym;
    return;
  }
  auto copyReg = [&](SymId &Dst, SymId &Src, bool Ok) {
    if (Ok && !Src)
      Src = fresh(MI, 2);  // name the unknown value, as for the stores
    SymId V = Ok ? Src : 0;
    if (Mark && V && Dst == V)
      RedundantLoads.insert(&MI);
    Dst = V;
  };
  if (N == "TAX") {
    copyReg(S.X, S.A, S.XW == W16);
    return;
  }
  if (N == "TAY") {
    copyReg(S.Y, S.A, S.XW == W16);
    return;
  }
  if (N == "TXA") {
    copyReg(S.A, S.X, S.M == W16 && S.XW == W16);
    C.ASP = false;
    return;
  }
  if (N == "TYA") {
    copyReg(S.A, S.Y, S.M == W16 && S.XW == W16);
    C.ASP = false;
    return;
  }
  if (N == "TXY") {
    copyReg(S.Y, S.X, S.XW == W16);
    return;
  }
  if (N == "TYX") {
    copyReg(S.X, S.Y, S.XW == W16);
    return;
  }

  // Direct-page stores: the staging stores are recognised here.
  if ((N == "STA_DP" || N == "STZ_DP" || N == "STX_DP" || N == "STY_DP") &&
      HasImm) {
    Width W = N == "STA_DP" || N == "STZ_DP" ? S.M : S.XW;
    SymId *Src = N == "STA_DP"   ? &S.A
                 : N == "STX_DP" ? &S.X
                 : N == "STY_DP" ? &S.Y
                                 : nullptr;
    // An unknown register value gets a name here: the store and every
    // later copy of it then compare equal.
    if (W == W16 && Src && !*Src)
      *Src = fresh(MI, 2);
    SymId V = Src ? *Src : constant(0);
    if (W == W16) {
      auto It = S.DP.find((unsigned)Imm);
      if (V && It != S.DP.end() && It->second == V) {
        // Writes what is already there.  Only the staging words are
        // deleted: they are compiler scratch, so nothing else observes the
        // store (the rest of the DP page is left to the passes that own it).
        if (Mark && (Imm == StageLo || Imm == StageBank))
          RedundantStores.insert(&MI);
        return;
      }
      killDPWord(S, Imm);
      if (V)
        S.DP[(unsigned)Imm] = V;
    } else {
      killDPWord(S, Imm);
    }
    return;
  }
  if (N == "STA_StackRel" && HasImm) {
    if (!C.SPKnown) {
      C.SR.clear();
      return;
    }
    int K = (int)Imm - C.SP;
    if (S.M == W16) {
      if (!S.A)
        S.A = fresh(MI, 2);  // name the unknown value, as for DP stores
      auto It = C.SR.find(K);
      if (S.A && It != C.SR.end() && It->second == S.A) {
        if (Mark)
          RedundantStores.insert(&MI);
        return;
      }
      killSRWord(C, K);
      if (S.A)
        C.SR[K] = S.A;
    } else {
      killSRWord(C, K);
    }
    return;
  }

  if (N == "ADJCALLSTACKDOWN" || N == "ADJCALLSTACKUP")
    return;  // no-ops once PEI has left them in place
  if (N == "ALLOCAfi" || N == "GETSP" || N == "SETSP") {
    // A TSC-based frame address that also moves S: forget the stack.
    setA(0);
    C.SR.clear();
    C.SPKnown = false;
    C.Pushes.clear();
    C.Carry = -1;
    return;
  }

  // A far-pointer access through the staging words, when the same two
  // words also sit in an IMG direct-page pair: it can use the pair in
  // place (W65816StackRelToImg puts a pointer's halves side by side for
  // this).  [dp],Y reads the low word at dp and the bank byte at dp+2.
  if (Mark && HasImm && Imm == StageLo && N.contains("_DPIndLong")) {
    auto Lo = S.DP.find(StageLo);
    auto Bank = S.DP.find(StageBank);
    if (Lo != S.DP.end() && Bank != S.DP.end() && Lo->second &&
        Bank->second) {
      for (const auto &KV : S.DP) {
        unsigned D = KV.first;
        if (D < ImgLow || D > ImgHigh - 2 || KV.second != Lo->second)
          continue;
        auto Hi = S.DP.find(D + 2);
        if (Hi != S.DP.end() && Hi->second == Bank->second) {
          Redirects[&MI] = D;
          break;
        }
      }
    }
  }

  // Everything else.  Anything outside the families this file knows
  // forgets everything; the rest loses exactly what it can change.
  if (!isKnownFamily(N)) {
    forgetAll(S, C);
    C.SPKnown = false;
    C.Pushes.clear();
    S.M = S.XW = WUnknown;
    return;
  }
  // The carry into a direct-page word leaves A alone, whatever it declares.
  bool HighInDP = startsWithAny(N, {"INC_HI_IF_", "DEC_HI_IF_"}) && isDPDirect(N);
  if (changesA(N) || (!HighInDP && MI.modifiesRegister(W65816::A, nullptr)))
    setA(0);
  if (changesX(N) || MI.modifiesRegister(W65816::X, nullptr))
    S.X = 0;
  if (changesY(N) || MI.modifiesRegister(W65816::Y, nullptr))
    S.Y = 0;
  if (changesCarry(N))
    C.Carry = -1;

  if (N == "MVN" || N == "MVP") {
    S.DP.clear();
    C.SR.clear();
    return;
  }
  if (isStoreName(N) || isRMWName(N) ||
      (MI.mayStore() && !isReadOnlyName(N))) {
    if (isDPDirect(N) && HasImm) {
      killDPWord(S, Imm);
    } else if (isDPIndexed(N)) {
      S.DP.clear();
    } else if (isStackRel(N) && HasImm && C.SPKnown) {
      killSRWord(C, (int)Imm - C.SP);
    } else if (HasImm && Imm == FrameDP && N.contains("_DPInd")) {
      C.SR.clear();  // a far frame's own slot
    } else if (isThroughPointer(N)) {
      // Through a pointer or an absolute address: never the DP page, nor
      // a slot no pointer reaches.
      for (auto It = C.SR.begin(); It != C.SR.end();)
        It = isPrivate(It->first) && isPrivate(It->first + 1) ? std::next(It)
                                                              : C.SR.erase(It);
    } else {
      S.DP.clear();
      C.SR.clear();
    }
  }
}

// ---------------------------------------------------------------------------

static FlowState meet(const FlowState &A, const FlowState &B) {
  if (A.Top)
    return B;
  if (B.Top)
    return A;
  FlowState R;
  R.Top = false;
  R.A = A.A == B.A ? A.A : 0;
  R.X = A.X == B.X ? A.X : 0;
  R.Y = A.Y == B.Y ? A.Y : 0;
  R.M = A.M == B.M ? A.M : WUnknown;
  R.XW = A.XW == B.XW ? A.XW : WUnknown;
  for (const auto &KV : A.DP) {
    auto It = B.DP.find(KV.first);
    if (It != B.DP.end() && It->second == KV.second)
      R.DP.insert(KV);
  }
  for (const auto &KV : A.SR) {
    auto It = B.SR.find(KV.first);
    if (It != B.SR.end() && It->second == KV.second)
      R.SR.insert(KV);
  }
  return R;
}

void W65816FarPtrStageReuse::analyse() {
  RedundantStores.clear();
  RedundantLoads.clear();
  Redirects.clear();
  ModeAt.clear();
  EntryY.clear();

  DenseMap<MachineBasicBlock *, FlowState> In, Out;
  ReversePostOrderTraversal<MachineFunction *> RPOT(MF);
  MachineBasicBlock *Entry = &MF->front();

  // With the stack tracked, a block starts at its own depth and slot facts
  // come in with the rest of the state.
  auto enter = [&](MachineBasicBlock &MBB, FlowState &S) {
    BlockCtx C;
    if (StackKnown) {
      auto It = EntrySP.find(&MBB);
      if (It != EntrySP.end()) {
        C.SP = It->second.SP;
        C.SPKnown = It->second.SPKnown;
        C.ASP = It->second.ASP;
        C.ASPDelta = It->second.ASPDelta;
        C.SR = std::move(S.SR);
      } else {
        C.SPKnown = false;
      }
    }
    S.SR.clear();
    return C;
  };

  bool Changed = true;
  unsigned Iter = 0;
  while (Changed && Iter++ < 64) {
    Changed = false;
    for (MachineBasicBlock *MBB : RPOT) {
      FlowState S;
      if (MBB == Entry) {
        S.Top = false;  // nothing known on entry, widths included
      } else {
        for (MachineBasicBlock *P : MBB->predecessors())
          S = meet(S, Out.lookup(P));
        if (S.Top)
          continue;  // no predecessor reached yet
      }
      In[MBB] = S;
      BlockCtx C = enter(*MBB, S);
      for (MachineInstr &MI : *MBB)
        transfer(MI, S, C, false);
      if (StackKnown && C.SPKnown)
        S.SR = std::move(C.SR);
      if (Out.lookup(MBB) != S) {
        Out[MBB] = S;
        Changed = true;
      }
    }
  }
  if (Changed) {
    // Did not converge: mark nothing.
    LLVM_DEBUG(dbgs() << "farptr-reuse: no fixed point in " << MF->getName()
                      << "\n");
    return;
  }
  for (MachineBasicBlock &MBB : *MF) {
    auto It = In.find(&MBB);
    if (It == In.end())
      continue;  // unreachable
    FlowState S = It->second;
    for (auto &KV : ConstSyms)
      if (S.Y && KV.second == S.Y)
        EntryY[&MBB] = KV.first;
    BlockCtx C = enter(MBB, S);
    for (MachineInstr &MI : MBB)
      transfer(MI, S, C, true);
  }
}

void W65816FarPtrStageReuse::computeLiveness() {
  DenseMap<const MachineBasicBlock *, unsigned> LiveIn;
  LiveOut.clear();
  bool Changed = true;
  while (Changed) {
    Changed = false;
    for (MachineBasicBlock *MBB : post_order(MF)) {
      unsigned Out = 0;
      if (MBB->succ_empty()) {
        // A plain return's own uses say what the caller reads; any other
        // way out (RTI, a jump out, a noreturn call) may read everything.
        auto Last = MBB->getLastNonDebugInstr();
        if (Last == MBB->end() || !isPlainReturn(*Last))
          Out = LiveAll;
      }
      for (MachineBasicBlock *Succ : MBB->successors())
        Out |= LiveIn.lookup(Succ);
      unsigned Live = Out;
      for (auto It = MBB->rbegin(); It != MBB->rend(); ++It) {
        if (It->isMetaInstruction() || It->isDebugInstr())
          continue;
        Effects E = effects(*It, modeM(*It));
        Live = (Live & ~defs(E)) | uses(E);
      }
      auto Seen = LiveIn.find(MBB);
      if (Seen == LiveIn.end() || Seen->second != Live ||
          LiveOut[MBB] != Out) {
        LiveOut[MBB] = Out;
        LiveIn[MBB] = Live;
        Changed = true;
      }
    }
  }
}

// The destination register of the loads and transfers this pass may
// delete: 0 A, 1 X, 2 Y, or -1 for anything else.
static int pureDest(StringRef N) {
  if (N == "LDA_DP" || N == "LDA_StackRel" || N == "LDA_Imm16" ||
      N == "LDAi16imm" || N == "TXA" || N == "TYA")
    return 0;
  if (N == "LDX_DP" || N == "LDX_Imm16" || N == "LDXi16imm" || N == "TAX" ||
      N == "TYX")
    return 1;
  if (N == "LDY_DP" || N == "LDY_Imm16" || N == "TAY" || N == "TXY")
    return 2;
  return -1;
}

// Load re-loads the value Reg already holds and is about to go: Reg now lives
// on from its earlier definition.  Take back the kill and dead flags on every
// way there, which said that nothing reads it before Load.  Later code relies
// on them (AsmPrinter's STZ for `lda #0 ; sta g` drops the LDA).
void W65816FarPtrStageReuse::keepAlive(MachineInstr &Load, Register Reg) {
  const TargetRegisterInfo *TRI = MF->getSubtarget().getRegisterInfo();
  SmallPtrSet<MachineBasicBlock *, 8> Seen;
  SmallVector<MachineBasicBlock *, 8> Work;
  auto walkBack = [&](MachineBasicBlock &MBB,
                      MachineBasicBlock::reverse_iterator It) {
    for (; It != MBB.rend(); ++It) {
      if (It->isDebugInstr())
        continue;
      Effects E = effects(*It, modeM(*It));
      bool Defines = It->modifiesRegister(Reg, TRI) ||
                     (Reg == W65816::A ? E.DefA
                      : Reg == W65816::X ? E.DefX : E.DefY);
      for (MachineOperand &MO : It->operands()) {
        if (!MO.isReg() || MO.getReg() != Reg)
          continue;
        if (MO.isDef())
          MO.setIsDead(false);
        else if (!Defines)
          MO.setIsKill(false);
      }
      if (Defines)
        return;
    }
    // It now comes in from the predecessors: foldEmptyFlagSaves asks the
    // live-in lists whether X is free.
    if (!MBB.isLiveIn(Reg))
      MBB.addLiveIn(Reg);
    for (MachineBasicBlock *Pred : MBB.predecessors())
      if (Seen.insert(Pred).second)
        Work.push_back(Pred);
  };
  walkBack(*Load.getParent(), std::next(Load.getReverseIterator()));
  while (!Work.empty()) {
    MachineBasicBlock *MBB = Work.pop_back_val();
    walkBack(*MBB, MBB->rbegin());
  }
}

// Delete in three phases, each against liveness that is exact for the code
// as it then stands:
//   1. stores that write what is already there (removes uses only);
//   2. loads / transfers of a value the register already holds, when N/Z
//      are dead after them.  This EXTENDS the life of the earlier
//      definition, so no dead-code decision may be taken in the same phase
//      (it would see stale liveness: the earlier definition looked dead
//      because this load used to redefine the register);
//   3. with liveness recomputed, loads / transfers whose result is dead,
//      walking each block backwards.  Deleting dead code only shrinks
//      liveness, so the phase's own deletions keep it conservative.
bool W65816FarPtrStageReuse::deleteDead() {
  bool Changed = false;
  for (MachineInstr *MI : RedundantStores) {
    MI->eraseFromParent();
    Changed = true;
  }
  RedundantStores.clear();

  auto walk = [&](function_ref<bool(MachineInstr &, const bool *)> Kill,
                  bool ValueStays) {
    computeLiveness();
    SmallVector<MachineInstr *, 16> Doomed;
    for (MachineBasicBlock &MBB : *MF) {
      // Blocks the liveness walk never reached keep everything.
      auto Found = LiveOut.find(&MBB);
      unsigned Out = Found != LiveOut.end() ? Found->second : LiveAll;
      bool Live[4] = {(Out & 1) != 0, (Out & 2) != 0, (Out & 4) != 0,
                      (Out & 8) != 0};
      for (auto It = MBB.rbegin(); It != MBB.rend(); ++It) {
        MachineInstr &MI = *It;
        if (MI.isMetaInstruction() || MI.isDebugInstr())
          continue;
        if (Kill(MI, Live)) {
          Doomed.push_back(&MI);
          continue;  // gone: neither its uses nor its defs count
        }
        Effects E = effects(MI, modeM(MI));
        unsigned L = (Live[0] ? 1u : 0u) | (Live[1] ? 2u : 0u) |
                     (Live[2] ? 4u : 0u) | (Live[3] ? 8u : 0u);
        L = (L & ~defs(E)) | uses(E);
        for (unsigned W = 0; W < 4; ++W)
          Live[W] = (L >> W) & 1u;
      }
    }
    if (ValueStays)
      for (MachineInstr *MI : Doomed) {
        const MCPhysReg Regs[] = {W65816::A, W65816::X, W65816::Y};
        keepAlive(*MI, Regs[pureDest(name(*MI))]);
      }
    for (MachineInstr *MI : Doomed)
      MI->eraseFromParent();
    return !Doomed.empty();
  };

  // Phase 2.  A deleted redundant load neither defines nor uses anything
  // any more, and the register it re-loaded stays live across its slot
  // because whatever read it still does -- exactly what "continue" models.
  if (walk([&](MachineInstr &MI, const bool *Live) {
        return pureDest(name(MI)) >= 0 && !Live[3] &&
               RedundantLoads.count(&MI);
      }, /*ValueStays=*/true))
    Changed = true;
  RedundantLoads.clear();

  // Phase 3.
  if (walk([&](MachineInstr &MI, const bool *Live) {
        int Dst = pureDest(name(MI));
        return Dst >= 0 && !Live[3] && !Live[Dst];
      }, /*ValueStays=*/false))
    Changed = true;
  return Changed;
}

// Needs the stack pointer tracked at every instruction (relative to
// function entry).  When the function forms a stack address (a local whose
// address is taken), only the register allocator's own spill slots are
// private: no pointer reaches those.
bool W65816FarPtrStageReuse::trackStack() {
  EntrySP.clear();
  Escapes = false;
  EntrySP[&MF->front()] = StackIn();
  // A join may forget what an earlier walk of its block relied on: again
  // until none does (each forgets at most twice).
  bool Again = true;
  while (Again) {
    Again = false;
    if (!trackStackOnce(Again))
      return false;
  }
  return true;
}

bool W65816FarPtrStageReuse::trackStackOnce(bool &Again) {
  const MachineFrameInfo &MFI = MF->getFrameInfo();
  KeyAt.clear();
  PullAt.clear();
  // A longjmp comes back to slots no edge shows the reads of.
  if (MFI.hasVarSizedObjects() || MF->exposesReturnsTwice())
    return false;
  // A frame over 255 bytes: the slots out of `off,s` reach are accessed
  // through $F6, which the prologue and every call's cleanup set to the
  // frame's S (an escape, below), as `ldy #off ; lda [$f6],y`.  Each must
  // show its offset here.
  bool FarFrame = MF->getInfo<W65816MachineFunctionInfo>()->getUsesDpFP();
  bool FPSet = false;
  int FPSP = 0;
  ReversePostOrderTraversal<MachineFunction *> RPOT(MF);
  for (MachineBasicBlock *MBB : RPOT) {
    auto It = EntrySP.find(MBB);
    if (It == EntrySP.end())
      continue;  // reached only by back edges; checked below
    int SP = It->second.SP;
    bool SPKnown = It->second.SPKnown;
    bool ASP = It->second.ASP;
    int ASPDelta = It->second.ASPDelta;
    int8_t Carry = -1;
    int64_t YOff = -1;  // Y's value where a constant set it
    for (MachineInstr &MI : *MBB) {
      if (MI.isMetaInstruction() || MI.isDebugInstr())
        continue;
      if (MI.isInlineAsm())
        return false;
      StringRef N = name(MI);
      Width M = modeM(MI);
      Width XW = modeX(MI);
      int64_t Imm = 0;
      bool HasImm = firstImm(MI, Imm);
      if (N == "ALLOCAfi" || N == "GETSP" || N == "SETSP")
        return false;  // a stack address is formed
      if (isStackRel(N) || N.ends_with("StackRelIndY")) {
        if (!HasImm || !SPKnown)
          return false;
        KeyAt[&MI] = (int)Imm - SP;
      }
      if (FarFrame && HasImm && Imm == FrameDP && N.contains("_DP")) {
        if (N == "STA_DP") {
          if (!ASP || (FPSet && FPSP != ASPDelta))
            return false;
          FPSet = true;
          FPSP = ASPDelta;
        } else if (N.ends_with("_DPIndLongY")) {
          if (!FPSet || YOff < 0)
            return false;
          if (!isStoreName(N))
            KeyAt[&MI] = (int)YOff - FPSP;
        } else if (N != "LDA_DP" && N != "PEI_DP") {
          return false;
        }
      }
      if (N == "LDY_Imm16" && HasImm)
        YOff = Imm;
      else if (MI.isCall() || changesY(N) || N == "PLY" || N == "TAY" ||
               N == "TXY" || MI.modifiesRegister(W65816::Y, nullptr))
        YOff = -1;
      // SP-derived A may only feed SP arithmetic and TCS.
      if (ASP) {
        bool SPUse = N == "CLC" || N == "SEC" || N == "TCS" ||
                     N == "ADC_Imm16" || N == "ADCi16imm" ||
                     N == "SBC_Imm16" || N == "SBCi16imm";
        if (!SPUse) {
          Effects E = effects(MI, M);
          if (E.UseA)
            Escapes = true;
          if (E.DefA || changesA(N) || N == "PLA" || N == "TXA" ||
              N == "TYA" || N == "TDC")
            ASP = false;
        } else if ((N.starts_with("ADC") || N.starts_with("SBC")) &&
                   (!HasImm || (N == "ADC_Imm16" && Carry != 0) ||
                    (N == "SBC_Imm16" && Carry != 1))) {
          Escapes = true;  // moved by we do not know what
          ASP = false;
        }
      }
      if (N == "TSC") {
        if (!SPKnown)
          return false;
        ASP = true;
        ASPDelta = SP;
        continue;
      }
      if (N == "TXS")
        return false;
      if (N == "TSX")
        Escapes = true;
      if (N == "CLC") {
        Carry = 0;
        continue;
      }
      if (N == "SEC") {
        Carry = 1;
        continue;
      }
      if (ASP && HasImm &&
          ((N == "ADC_Imm16" && Carry == 0) || N == "ADCi16imm")) {
        ASPDelta -= (int)Imm;
        Carry = -1;
        continue;
      }
      if (ASP && HasImm &&
          ((N == "SBC_Imm16" && Carry == 1) || N == "SBCi16imm")) {
        ASPDelta += (int)Imm;
        Carry = -1;
        continue;
      }
      if (N == "TCS") {
        if (!ASP)
          return false;
        SP = ASPDelta;
        SPKnown = true;
        ASP = FarFrame;  // A is S still: `tcs ; sta $f6`
        continue;
      }
      int Bytes = 0;
      if (N == "PHA" || N == "PLA")
        Bytes = M == W16 ? 2 : M == W8 ? 1 : -1;
      else if (N == "PHX" || N == "PHY" || N == "PLX" || N == "PLY")
        Bytes = XW == W16 ? 2 : XW == W8 ? 1 : -1;
      else if (N == "PHP" || N == "PLP" || N == "PHB" || N == "PHK" ||
               N == "PLB")
        Bytes = 1;
      else if (N == "PHD" || N == "PLD" || N == "PEA" || N == "PEI_DP" ||
               N == "PER" || N == "PUSH16" || N == "PUSH16X")
        Bytes = 2;
      if (Bytes < 0 || (Bytes && !SPKnown))
        return false;
      if (N.starts_with("PH") || N.starts_with("PE") || N.starts_with("PUSH"))
        SP += Bytes;
      else if (N.starts_with("PL")) {
        PullAt[&MI] = {1 - SP, Bytes};
        SP -= Bytes;
      }
      if (N == "REP" || N == "SEP" || N == "PLP")
        Carry = -1;
      if (!N.starts_with("PH") && !N.starts_with("PL") &&
          effects(MI, M).DefNZ)
        Carry = -1;
    }
    StackIn Out;
    Out.SP = SP;
    Out.SPKnown = SPKnown;
    Out.ASP = ASP;
    Out.ASPDelta = ASPDelta;
    for (MachineBasicBlock *S : MBB->successors()) {
      auto Found = EntrySP.find(S);
      if (Found == EntrySP.end()) {
        EntrySP[S] = Out;
        continue;
      }
      StackIn &In = Found->second;
      if (In == Out)
        continue;
      StackIn Met = In;
      if (!(In.ASP && Out.ASP && In.ASPDelta == Out.ASPDelta)) {
        // A stack address on one path only: whatever reads A there is not
        // followed.
        if (In.ASP || Out.ASP)
          Escapes = true;
        Met.ASP = false;
      }
      if (!In.SPKnown || !Out.SPKnown || In.SP != Out.SP) {
        if (!Met.ASP)
          return false;
        Met.SPKnown = false;
      }
      if (!(Met == In)) {
        In = Met;
        Again = true;
      }
    }
  }
  // The frame's own bytes: normalised offsets FrameLow..0 (S + 1 .. S +
  // frame size after the prologue's TCS).  Above them sit the return address
  // and the incoming arguments, which the caller may read back; below them
  // what is pushed for a call, which the callee reads.
  int Size = (int)MFI.getStackSize();
  FrameLow = 1 - Size;
  Private.clear();
  Private.resize(Size, !Escapes);
  if (Escapes)
    for (int Pass = 0; Pass < 2; ++Pass)
      for (int FI = 0, E = MFI.getObjectIndexEnd(); FI != E; ++FI) {
        bool Spill = MFI.isSpillSlotObjectIndex(FI);
        if (MFI.isDeadObjectIndex(FI) || Spill != (Pass == 0))
          continue;
        int First = (int)MFI.getObjectOffset(FI) + 1;
        for (int B = 0, N = (int)MFI.getObjectSize(FI); B < N; ++B)
          if (First + B >= FrameLow && First + B <= 0)
            Private[First + B - FrameLow] = Spill;
      }
  return true;
}

// Frame stores nothing reads before the slot is written again or the
// function returns: a backward liveness over the frame's bytes.  The
// register allocator and the two-address rewrites leave many (`sta 5,s ;
// eor 7,s ; sta 5,s`), and one read anywhere else in the function used to
// keep every store to that slot.
bool W65816FarPtrStageReuse::deleteDeadStackStores() {
  StackKnown = trackStack();
  if (!StackKnown || Private.none())
    return false;
  int Size = (int)Private.size();
  int Low = FrameLow;
  const BitVector &May = Private;
  computeLiveness();
  // Walks MBB backwards from Live; Dead gets the stores to delete.
  auto walk = [&](MachineBasicBlock &MBB, BitVector &Live,
                  SmallVectorImpl<MachineInstr *> *Dead) {
    auto each = [&](int K, int Bytes, function_ref<void(unsigned)> F) {
      for (int B = 0; B < Bytes; ++B)
        if (K + B >= Low && K + B <= 0)
          F((unsigned)(K + B - Low));
    };
    auto read = [&](unsigned I) { Live.set(I); };
    auto RegsOut = LiveOut.find(&MBB);
    unsigned Regs = RegsOut != LiveOut.end() ? RegsOut->second : LiveAll;
    for (auto It = MBB.rbegin(); It != MBB.rend(); ++It) {
      if (It->isMetaInstruction() || It->isDebugInstr())
        continue;
      // A pull into a register nothing reads only moves S.
      StringRef N = name(*It);
      unsigned To = N == "PLA" ? 1u : N == "PLX" ? 2u : N == "PLY" ? 4u : 0u;
      bool Releases = To && !(Regs & To);
      Effects E = effects(*It, modeM(*It));
      Regs = (Regs & ~defs(E)) | uses(E);
      auto Pull = PullAt.find(&*It);
      if (Pull != PullAt.end() && !Releases)
        each(Pull->second.first, Pull->second.second, read);
      auto Found = KeyAt.find(&*It);
      if (Found == KeyAt.end())
        continue;
      int K = Found->second;
      if (N != "STA_StackRel") {
        // Loads, ALU operands, (sr,S),Y pointers and anything unknown on
        // the stack: all reads, two bytes to be safe.
        each(K, 2, read);
        continue;
      }
      Width M = modeM(*It);
      if (M == WUnknown)
        continue;
      int Bytes = M == W16 ? 2 : 1;
      if (Dead && K >= Low && K + Bytes - 1 <= 0) {
        bool Keep = false;
        each(K, Bytes, [&](unsigned I) { Keep |= Live[I] || !May[I]; });
        if (!Keep)
          Dead->push_back(&*It);
      }
      each(K, Bytes, [&](unsigned I) { Live.reset(I); });
    }
  };
  auto liveOut = [](DenseMap<MachineBasicBlock *, BitVector> &In,
                    MachineBasicBlock &MBB, int N) {
    BitVector Live(N);
    for (MachineBasicBlock *S : MBB.successors()) {
      auto Found = In.find(S);
      if (Found != In.end())
        Live |= Found->second;
    }
    return Live;
  };
  DenseMap<MachineBasicBlock *, BitVector> LiveInto;
  bool Iterate = true;
  while (Iterate) {
    Iterate = false;
    for (MachineBasicBlock *MBB : post_order(MF)) {
      BitVector Live = liveOut(LiveInto, *MBB, Size);
      walk(*MBB, Live, nullptr);
      auto Found = LiveInto.find(MBB);
      if (Found == LiveInto.end() || Found->second != Live) {
        LiveInto[MBB] = Live;
        Iterate = true;
      }
    }
  }
  SmallVector<MachineInstr *, 16> Dead;
  for (MachineBasicBlock *MBB : post_order(MF)) {
    BitVector Live = liveOut(LiveInto, *MBB, Size);
    walk(*MBB, Live, &Dead);
  }
  for (MachineInstr *MI : Dead)
    MI->eraseFromParent();
  return !Dead.empty();
}

bool W65816FarPtrStageReuse::runRound() {
  analyse();
  bool Changed = deleteDead();
  if (Changed)
    analyse();  // ModeAt must describe the surviving instructions
  if (deleteDeadStackStores())
    Changed = true;
  if (deleteDeadImgStores())
    Changed = true;
  if (Changed)
    analyse();  // and the redirects the instructions as they now stand
  if (redirectToHomes())
    Changed = true;
  return Changed;
}

// Staging words an instruction may read: bit 0 = $E0/$E1, bit 1 = $E2/$E3.
// They are compiler scratch, never part of the ABI: a call does not read
// them (it clobbers them, stageDefs; the runtime helpers that use $E0..
// fill it themselves from their arguments, and an indirect call's vector
// is $B8), nor does a plain return.  Other ways out and anything
// unmodelled read both.
unsigned W65816FarPtrStageReuse::stageReads(const MachineInstr &MI) const {
  if (MI.isCall())
    return 0;
  if (MI.isReturn() && !MI.isInlineAsm())
    return isPlainReturn(MI) ? 0 : 3;
  if (stageDefs(MI))
    return 0;
  int64_t First = 0, Len = 0;
  switch (dpOperand(MI, First, Len)) {
  case DPNone:
    return 0;
  case DPAny:
    return 3;
  case DPBytes:
    break;
  }
  unsigned R = 0;
  if (First < StageLo + 2 && First + Len > StageLo)
    R |= 1;
  if (First < StageBank + 2 && First + Len > StageBank)
    R |= 2;
  return R;
}

// The direct-page bytes an instruction other than a call or a return may
// access by its operand.
W65816FarPtrStageReuse::DPOperand
W65816FarPtrStageReuse::dpOperand(const MachineInstr &MI, int64_t &First,
                                  int64_t &Len) const {
  if (MI.isInlineAsm())
    return DPAny;
  StringRef N = name(MI);
  // Register-only instructions (mode, stack, transfer and flag ops) are
  // outside isKnownFamily because transfer() handles them first.  TCD and
  // PLD are not here: they move the direct page itself.
  static const char *const RegOnly[] = {
      "REP", "SEP", "PHP", "PLP", "PHA", "PLA", "PHX", "PLX", "PHY", "PLY",
      "PHB", "PLB", "PHK", "PHD", "CLC", "SEC", "CLI", "SEI", "CLD", "SED",
      "CLV", "NOP", "TAX", "TAY", "TXA", "TYA", "TXY", "TYX", "TSC", "TCS",
      "TSX", "TXS", "PEA", "PER", "PUSH16", "PUSH16X"};
  for (const char *R : RegOnly)
    if (N == R)
      return DPNone;
  if (N == "PEI_DP") {
    Len = 2;
    return firstImm(MI, First) ? DPBytes : DPAny;
  }
  if (!isKnownFamily(N))
    return DPAny;
  if (!N.contains("_DP"))
    return DPNone;
  if (isDPIndexed(N) || N.contains("_DPIndX") || !firstImm(MI, First))
    return DPAny;
  Len = N.contains("_DPIndLong") ? 3 : 2;
  return DPBytes;
}

// Stores to the IMG words ($C0..$DF) nothing reads before they are written
// again or the function returns.  The caller reads $C0..$CF back (they are
// callee-saved); a call reads only what its operands name, and is not
// trusted to overwrite anything.
bool W65816FarPtrStageReuse::deleteDeadImgStores() {
  static const MCPhysReg Img[16] = {
      W65816::IMG8, W65816::IMG9, W65816::IMG10, W65816::IMG11,
      W65816::IMG12, W65816::IMG13, W65816::IMG14, W65816::IMG15,
      W65816::IMG0, W65816::IMG1, W65816::IMG2, W65816::IMG3,
      W65816::IMG4, W65816::IMG5, W65816::IMG6, W65816::IMG7};
  if (MF->exposesReturnsTwice())
    return false;
  auto bytes = [](int64_t First, int64_t Len) {
    uint32_t B = 0;
    for (int64_t I = First; I < First + Len; ++I)
      if (I >= ImgLow && I < ImgLow + 32)
        B |= 1u << (I - ImgLow);
    return B;
  };
  auto named = [&](const MachineInstr &MI) {
    uint32_t B = 0;
    for (unsigned I = 0; I < 16; ++I)
      if (MI.readsRegister(Img[I], nullptr))
        B |= 3u << (2 * I);
    return B;
  };
  auto walk = [&](MachineBasicBlock &MBB, uint32_t Live,
                  SmallVectorImpl<MachineInstr *> *Dead) {
    for (auto It = MBB.rbegin(); It != MBB.rend(); ++It) {
      MachineInstr &MI = *It;
      if (MI.isMetaInstruction() || MI.isDebugInstr())
        continue;
      Live |= named(MI);
      if (MI.isCall())
        continue;
      if (MI.isReturn() && !MI.isInlineAsm()) {
        Live |= isPlainReturn(MI) ? 0xFFFFu : ~0u;
        continue;
      }
      int64_t First = 0, Len = 0;
      DPOperand Op = dpOperand(MI, First, Len);
      if (Op == DPNone)
        continue;
      if (Op == DPAny) {
        Live = ~0u;
        continue;
      }
      StringRef N = name(MI);
      bool ByA = N == "STA_DP" || N == "STZ_DP";
      if (!ByA && N != "STX_DP" && N != "STY_DP") {
        Live |= bytes(First, Len);
        continue;
      }
      Width W = ByA ? modeM(MI) : modeX(MI);
      if (W == WUnknown)
        continue;
      Len = W == W16 ? 2 : 1;
      uint32_t B = bytes(First, Len);
      if (Dead && B && First >= ImgLow && First + Len <= ImgLow + 32 &&
          !(Live & B))
        Dead->push_back(&MI);
      Live &= ~B;
    }
    return Live;
  };
  DenseMap<MachineBasicBlock *, uint32_t> LiveInto;
  auto liveOut = [&](MachineBasicBlock &MBB) {
    uint32_t Live = 0;
    if (MBB.succ_empty()) {
      auto Last = MBB.getLastNonDebugInstr();
      if (Last == MBB.end() || !isPlainReturn(*Last))
        Live = ~0u;
    }
    for (MachineBasicBlock *S : MBB.successors())
      Live |= LiveInto.lookup(S);
    return Live;
  };
  bool Iterate = true;
  while (Iterate) {
    Iterate = false;
    for (MachineBasicBlock *MBB : post_order(MF)) {
      uint32_t Live = walk(*MBB, liveOut(*MBB), nullptr);
      auto Found = LiveInto.find(MBB);
      if (Found == LiveInto.end() || Found->second != Live) {
        LiveInto[MBB] = Live;
        Iterate = true;
      }
    }
  }
  SmallVector<MachineInstr *, 16> Dead;
  for (MachineBasicBlock *MBB : post_order(MF))
    walk(*MBB, liveOut(*MBB), &Dead);
  for (MachineInstr *MI : Dead)
    MI->eraseFromParent();
  return !Dead.empty();
}

// Staging words a 16-bit store overwrites whole, or a call clobbers (same
// bits).
unsigned W65816FarPtrStageReuse::stageDefs(const MachineInstr &MI) const {
  if (MI.isCall())
    return 3;
  StringRef N = name(MI);
  Width W = N == "STA_DP" || N == "STZ_DP"   ? modeM(MI)
            : N == "STX_DP" || N == "STY_DP" ? modeX(MI)
                                             : WUnknown;
  int64_t Imm = 0;
  if (W != W16 || !firstImm(MI, Imm))
    return 0;
  return Imm == StageLo ? 1u : Imm == StageBank ? 2u : 0u;
}

// Point the accesses analyse() matched to their pointer's own DP pair,
// then delete the staging stores nothing reads any more.  The loads that
// fed them die with them, in the next round's deleteDead.
bool W65816FarPtrStageReuse::redirectToHomes() {
  if (Redirects.empty())
    return false;
  for (auto &KV : Redirects)
    for (MachineOperand &MO : KV.first->operands())
      if (MO.isImm()) {
        MO.setImm(KV.second);
        break;
      }
  Redirects.clear();

  DenseMap<const MachineBasicBlock *, unsigned> LiveIn, Out;
  auto outOf = [&](const MachineBasicBlock *MBB) {
    unsigned O = 0;
    if (MBB->succ_empty()) {
      auto Last = MBB->getLastNonDebugInstr();
      if (Last == MBB->end() || !isPlainReturn(*Last))
        O = 3;
    }
    for (const MachineBasicBlock *Succ : MBB->successors())
      O |= LiveIn.lookup(Succ);
    return O;
  };
  bool Iterate = true;
  while (Iterate) {
    Iterate = false;
    for (MachineBasicBlock *MBB : post_order(MF)) {
      unsigned Live = outOf(MBB);
      Out[MBB] = Live;
      for (auto It = MBB->rbegin(); It != MBB->rend(); ++It) {
        if (It->isMetaInstruction() || It->isDebugInstr())
          continue;
        Live = (Live & ~stageDefs(*It)) | stageReads(*It);
      }
      if (LiveIn.lookup(MBB) != Live || !LiveIn.count(MBB)) {
        LiveIn[MBB] = Live;
        Iterate = true;
      }
    }
  }
  SmallVector<MachineInstr *, 8> Doomed;
  for (MachineBasicBlock &MBB : *MF) {
    auto Found = Out.find(&MBB);
    unsigned Live = Found != Out.end() ? Found->second : 3u;
    for (auto It = MBB.rbegin(); It != MBB.rend(); ++It) {
      if (It->isMetaInstruction() || It->isDebugInstr())
        continue;
      unsigned D = stageDefs(*It);
      // Only the stores go; a call's clobber just ends the liveness.
      if (D && !It->isCall() && !(Live & D)) {
        Doomed.push_back(&*It);
        continue;
      }
      Live = (Live & ~D) | stageReads(*It);
    }
  }
  for (MachineInstr *MI : Doomed)
    MI->eraseFromParent();
  return true;
}

bool W65816FarPtrStageReuse::runOnMachineFunction(MachineFunction &Fn) {
  if (skipFunction(Fn.getFunction()) || getenv("W65816_DISABLE_FARPTR_REUSE"))
    return false;
  MF = &Fn;
  TII = Fn.getSubtarget<W65816Subtarget>().getInstrInfo();
  FreshSyms.clear();
  ConstSyms.clear();
  NextSym = 1;
  StackKnown = false;
  analyse();  // the register widths trackStack needs
  StackKnown = trackStack();
  bool Changed = !getenv("W65816_DISABLE_INDEX_WALKS") && indexWalks();
  for (unsigned Round = 0; Round < 6; ++Round) {
    if (!runRound())
      break;
    Changed = true;
  }
  Changed |= dropFlagTransfers();
  Changed |= foldEmptyFlagSaves();
  if (foldSavedCompare()) {
    Changed = true;
    for (unsigned Round = 0; Round < 6 && runRound(); ++Round)
      ;
  }
  return Changed;
}

// W65816StackSlotCleanup keeps a branch's flags alive across the loads
// between its compare and the branch with PHP / PLP or, when X is free,
// with `TAX ... CPX #k` in place of the CMP #k.  Once this pass (or
// StackRelToImg before it) has deleted every one of those loads, what is
// left is a no-op PHP ; PLP (7 cycles) or a TAX ; CPX #k that CMP #k does
// in 3, when nothing reads X after it.
// Registers and flags live just before At.
unsigned W65816FarPtrStageReuse::liveBefore(
    MachineBasicBlock &MBB, MachineBasicBlock::iterator At) const {
  auto Out = LiveOut.find(&MBB);
  unsigned Live = Out != LiveOut.end() ? Out->second : LiveAll;
  for (auto It = MBB.end(); It != At;) {
    --It;
    if (It->isMetaInstruction() || It->isDebugInstr())
      continue;
    Effects E = effects(*It, modeM(*It));
    Live = (Live & ~defs(E)) | uses(E);
  }
  return Live;
}

static bool readsImgWord(const MachineInstr &MI, int64_t At) {
  static const MCPhysReg Img[16] = {
      W65816::IMG8, W65816::IMG9, W65816::IMG10, W65816::IMG11,
      W65816::IMG12, W65816::IMG13, W65816::IMG14, W65816::IMG15,
      W65816::IMG0, W65816::IMG1, W65816::IMG2, W65816::IMG3,
      W65816::IMG4, W65816::IMG5, W65816::IMG6, W65816::IMG7};
  for (int I = 0; I < 16; ++I)
    if (std::abs(int64_t(ImgLow + 2 * I) - At) < 2 &&
        MI.readsRegister(Img[I], nullptr))
      return true;
  return false;
}

// Whether the IMG word at At may be read, before it is written, on some path
// from the start of From.
bool W65816FarPtrStageReuse::imgWordRead(MachineBasicBlock &From,
                                         int64_t At) const {
  SmallPtrSet<MachineBasicBlock *, 8> Seen = {&From};
  SmallVector<MachineBasicBlock *, 8> Work = {&From};
  while (!Work.empty()) {
    MachineBasicBlock *MBB = Work.pop_back_val();
    bool Written = false;
    for (MachineInstr &MI : *MBB) {
      if (MI.isMetaInstruction() || MI.isDebugInstr())
        continue;
      if (readsImgWord(MI, At))
        return true;
      if (MI.isCall())
        continue;
      if (MI.isReturn()) {
        // $C0..$CF belong to the caller.
        if (!isPlainReturn(MI) || At < ImgLow + 16)
          return true;
        Written = true;
        break;
      }
      int64_t First = 0, Len = 0;
      DPOperand Op = dpOperand(MI, First, Len);
      if (Op == DPAny)
        return true;
      if (Op == DPNone || First >= At + 2 || First + Len <= At)
        continue;
      if (name(MI) != "STA_DP" || First != At || modeM(MI) != W16)
        return true;
      Written = true;
      break;
    }
    if (Written)
      continue;
    if (MBB->succ_empty())
      return true;
    for (MachineBasicBlock *S : MBB->successors())
      if (Seen.insert(S).second)
        Work.push_back(S);
  }
  return false;
}

static bool reaches(MachineBasicBlock &From, const MachineBasicBlock &To) {
  SmallPtrSet<MachineBasicBlock *, 16> Seen = {&From};
  SmallVector<MachineBasicBlock *, 16> Work = {&From};
  while (!Work.empty())
    for (MachineBasicBlock *S : Work.pop_back_val()->successors()) {
      if (S == &To)
        return true;
      if (Seen.insert(S).second)
        Work.push_back(S);
    }
  return false;
}

// A loop of one block that reads or writes through pointers it steps itself,
//
//   L: ldy #0 ; lda [p],y ; ... ; inc p ; bne + ; inc p+2 ; + ... ; bne L
//
// steps Y instead and leaves the pointers where they are:
//
//      ldy #0
//   L: lda [p],y ; ... ; iny ; bne + ; inc p+2 ; + ... ; bne L
//
// The processor adds Y to all 24 bits of p, so when Y comes round to 0 the
// bank steps, as it did when p's low word came round: a walk may be of any
// length and start anywhere.  (Y may also start from 1, where LSR has made
// the pointer start one early.)  Several pointers that take the same step share
// Y.  The same goes for 16-bit pointers in stack slots, `lda (d,s),y` with
// `lda d,s ; inc a ; sta d,s`: those never had a bank to step.
//
// A pointer that is read after the loop gets Y added there.  With its bank that
// costs what some five turns save, so an inner loop, which may well be over
// sooner (the scans of a quicksort), is left alone then.
bool W65816FarPtrStageReuse::indexWalk(MachineBasicBlock &Loop) {
  if (!Loop.isSuccessor(&Loop) || Loop.pred_size() != 2 ||
      Loop.succ_size() != 2)
    return false;
  MachineBasicBlock *Pre = nullptr, *Exit = nullptr;
  for (MachineBasicBlock *P : Loop.predecessors())
    if (P != &Loop)
      Pre = P;
  for (MachineBasicBlock *S : Loop.successors())
    if (S != &Loop)
      Exit = S;
  if (!Pre || !Exit || Pre->succ_size() != 1 || Exit->isEHPad())
    return false;

  struct Walk {
    bool Far;
    int64_t At;                          // direct-page address or stack offset
    SmallVector<MachineInstr *, 6> Step;
    MachineInstr *High = nullptr;        // the bank's step, which stays
  };
  SmallVector<Walk, 4> Walks;
  SmallVector<MachineInstr *, 16> Body;
  for (MachineInstr &MI : Loop)
    if (!MI.isMetaInstruction() && !MI.isDebugInstr())
      Body.push_back(&MI);

  // The steps.  All by the same amount; 2 keeps Y even, so that it cannot
  // step over 0.
  int64_t By = 0;
  size_t FirstStep = Body.size();
  SmallPtrSet<MachineInstr *, 16> InStep;
  for (size_t I = 0; I < Body.size(); ++I) {
    auto op = [&](size_t J) {
      return I + J < Body.size() ? name(*Body[I + J]) : StringRef();
    };
    auto imm = [&](size_t J) {
      int64_t V = -1;
      for (const MachineOperand &MO : Body[I + J]->operands())
        if (MO.isImm())
          V = MO.getImm();
      return V;
    };
    Walk W;
    int64_t K = 1;
    size_t Len;
    if (op(0) == "INC_DP" && op(1) == "INC_HI_IF_CARRY_DP" &&
        imm(1) == imm(0) + 2) {
      W.Far = true;
      Len = 2;
    } else if (op(0) == "LDA_DP" && op(1) == "ADCi16imm" &&
               op(2) == "STA_DP" && op(3) == "INC_HI_IF_CSET_DP" &&
               imm(1) == 2 && imm(2) == imm(0) && imm(3) == imm(0) + 2) {
      W.Far = true;
      K = 2;
      Len = 4;
    } else if (op(0) == "LDA_StackRel" &&
               (op(1) == "INA" || op(1) == "INA_PSEUDO" ||
                (op(1) == "ADCi16imm" && (imm(1) == 1 || imm(1) == 2))) &&
               op(2) == "STA_StackRel" && imm(2) == imm(0)) {
      W.Far = false;
      K = op(1) == "ADCi16imm" ? imm(1) : 1;
      Len = 3;
    } else {
      continue;
    }
    W.At = imm(0);
    // Only a pointer the loop goes through; it may count other things.
    if (none_of(Body, [&](MachineInstr *MI) {
          int64_t V;
          return name(*MI).ends_with(W.Far ? "_DPIndLongY" : "_StackRelIndY") &&
                 firstImm(*MI, V) && V == W.At;
        }))
      continue;
    if (any_of(Walks, [&](const Walk &O) {
          return O.Far == W.Far && std::abs(O.At - W.At) < 4;
        }) ||
        (By && By != K))
      return false;
    if (W.Far ? W.At < ImgLow || W.At + 4 > ImgLow + 32
              : !StackKnown || !isPrivate(KeyAt.lookup(Body[I])) ||
                    !isPrivate(KeyAt.lookup(Body[I]) + 1))
      return false;
    By = K;
    FirstStep = std::min(FirstStep, I);
    for (size_t J = 0; J < Len; ++J) {
      if (J + 1 < Len || !W.Far)
        W.Step.push_back(Body[I + J]);
      if (modeM(*Body[I + J]) != W16 || modeX(*Body[I + J]) != W16)
        return false;
      InStep.insert(Body[I + J]);
    }
    if (W.Far)
      W.High = Body[I + Len - 1];
    // What the step leaves behind, in A, the flags and C, changes.
    auto After = std::next(Body[I + Len - 1]->getIterator());
    unsigned Gone = 8u | (Len > 2 ? 1u : 0u);
    if ((liveBefore(Loop, After) & Gone) || !carryDeadFrom(Loop, After))
      return false;
    Walks.push_back(std::move(W));
    I += Len - 1;
  }
  if (Walks.empty())
    return false;

  // Everything else: Y is one constant, and only for these pointers, ahead of
  // their steps; and nothing else looks at them.
  SmallVector<MachineInstr *, 2> Sets;
  auto Enters = EntryY.find(&Loop);
  int64_t From = Enters != EntryY.end() ? Enters->second : -1;
  bool IsSet = From >= 0;
  bool Accessed = false;
  for (size_t I = 0; I < Body.size(); ++I) {
    MachineInstr &MI = *Body[I];
    if (InStep.count(&MI))
      continue;
    StringRef N = name(MI);
    if (MI.isCall() || MI.isInlineAsm() ||
        startsWithAny(N, {"PH", "PL", "PE", "PUSH", "TCS", "TXS", "TCD"}))
      return false;
    int64_t Imm = 0;
    bool HasImm = firstImm(MI, Imm);
    if (N == "LDY_Imm16" && HasImm) {
      // One ahead of every access decides; what came in is not used then.
      if (!IsSet || (From != Imm && Sets.empty() && !Accessed))
        From = Imm;
      if (From != Imm)
        return false;
      Sets.push_back(&MI);
      IsSet = true;
      continue;
    }
    bool ByFar = N.ends_with("_DPIndLongY"), ByNear = N.ends_with("_StackRelIndY");
    if (HasImm && (ByFar || ByNear)) {
      Accessed = true;
      if (I > FirstStep || !IsSet || modeX(MI) != W16 ||
          none_of(Walks, [&](const Walk &W) {
            return W.Far == ByFar && W.At == Imm;
          }))
        return false;
      continue;
    }
    if (effects(MI, modeM(MI)).UseY || changesY(N) || N == "TAY" ||
        N == "TXY" || MI.modifiesRegister(W65816::Y, nullptr))
      return false;
    int64_t First = 0, Len = 0;
    DPOperand Op = dpOperand(MI, First, Len);
    if (Op == DPAny)
      return false;
    for (const Walk &W : Walks) {
      if (W.Far) {
        if ((Op == DPBytes && First < W.At + 4 && First + Len > W.At) ||
            readsImgWord(MI, W.At) || readsImgWord(MI, W.At + 2))
          return false;
      } else if (isStackRel(N) && (!HasImm || std::abs(Imm - W.At) < 2)) {
        return false;
      }
    }
  }

  if (From < 0 || From > 0xFF || From % By)
    return false;

  // Y and the flags around the loop.
  if ((liveBefore(Loop, Loop.begin()) & 8u) ||
      (liveBefore(*Exit, Exit->begin()) & 4u))
    return false;
  size_t Far = count_if(Walks, [](const Walk &W) { return W.Far; });
  auto Tail = Pre->getFirstTerminator();
  if (Tail != Pre->end() && (liveBefore(*Pre, Tail) & (4u | 8u)) & ~4u)
    return false;

  // The pointers wanted after the loop.
  SmallVector<const Walk *, 4> Fix;
  for (const Walk &W : Walks)
    if (!W.Far || imgWordRead(*Exit, W.At) || imgWordRead(*Exit, W.At + 2))
      Fix.push_back(&W);
  if (any_of(Fix, [&](const Walk *W) {
        return W->Far && imgWordRead(*Exit, W->At + 2);
      }) && reaches(*Exit, Loop))
    return false;
  if (!Fix.empty()) {
    auto Begin = Exit->getFirstNonDebugInstr();
    if (Exit->pred_size() != 1 || Begin == Exit->end() ||
        modeM(*Begin) != W16 || modeX(*Begin) != W16 ||
        (liveBefore(*Exit, Begin) & (1u | 8u)) || !carryDeadFrom(*Exit, Begin))
      return false;
  }

  DebugLoc DL = Body[FirstStep]->getDebugLoc();
  auto At = Body[FirstStep]->getIterator();
  for (int64_t I = 0; I < By; ++I)
    BuildMI(Loop, At, DL, TII->get(W65816::INY))
        .addReg(W65816::Y, RegState::ImplicitDefine)
        .addReg(W65816::Y, RegState::Implicit);
  size_t Done = 0;
  for (Walk &W : Walks) {
    if (W.Far) {
      // The bank's own `inc` has changed Z since.
      if (Done++)
        BuildMI(Loop, At, DL, TII->get(W65816::CPY_Imm16))
            .addImm(0)
            .addReg(W65816::Y, RegState::Implicit);
      BuildMI(Loop, At, DL, TII->get(W65816::INC_HI_IF_CARRY_DP))
          .addImm(W.At + 2);
      W.High->eraseFromParent();
    }
  }
  assert(Done == Far);
  (void)Far;
  for (const Walk *W : Fix) {
    auto Begin = Exit->getFirstNonDebugInstr();
    auto add = [&](unsigned Opc, int64_t Imm) {
      BuildMI(*Exit, Begin, DL, TII->get(Opc)).addImm(Imm);
    };
    bool High = W->Far && imgWordRead(*Exit, W->At + 2);
    BuildMI(*Exit, Begin, DL, TII->get(W65816::TYA));
    BuildMI(*Exit, Begin, DL, TII->get(W65816::CLC));
    add(W->Far ? W65816::ADC_DP : W65816::ADC_StackRel, W->At);
    if (From && !High) {
      BuildMI(*Exit, Begin, DL, TII->get(W65816::SEC));
      add(W65816::SBC_Imm16, From);
    }
    add(W->Far ? W65816::STA_DP : W65816::STA_StackRel, W->At);
    if (!High)
      continue;
    add(W65816::LDA_DP, W->At + 2);
    add(W65816::ADC_Imm16, 0);
    add(W65816::STA_DP, W->At + 2);
    if (From) {
      add(W65816::LDA_DP, W->At);
      BuildMI(*Exit, Begin, DL, TII->get(W65816::SEC));
      add(W65816::SBC_Imm16, From);
      add(W65816::STA_DP, W->At);
      add(W65816::LDA_DP, W->At + 2);
      add(W65816::SBC_Imm16, 0);
      add(W65816::STA_DP, W->At + 2);
    }
  }
  for (Walk &W : Walks)
    for (MachineInstr *MI : W.Step)
      MI->eraseFromParent();
  for (MachineInstr *MI : Sets)
    MI->eraseFromParent();
  if (Enters == EntryY.end() || Enters->second != From)
    BuildMI(*Pre, Pre->getFirstTerminator(), DL, TII->get(W65816::LDY_Imm16))
        .addDef(W65816::Y, RegState::Implicit)
        .addImm(From);
  if (!Loop.isLiveIn(W65816::Y))
    Loop.addLiveIn(W65816::Y);
  if (!Fix.empty() && !Exit->isLiveIn(W65816::Y))
    Exit->addLiveIn(W65816::Y);
  return true;
}

bool W65816FarPtrStageReuse::indexWalks() {
  if (MF->exposesReturnsTwice())
    return false;
  bool Changed = false;
  for (MachineBasicBlock &MBB : *MF) {
    if (!MBB.isSuccessor(&MBB))
      continue;
    analyse();
    computeLiveness();
    if (!indexWalk(MBB))
      continue;
    Changed = true;
    StackKnown = trackStack();
  }
  if (Changed)
    analyse();
  return Changed;
}

// `and #255 ; tax ; txa ; bne`: the pair is there for its flags, which the
// `and` has set already.
bool W65816FarPtrStageReuse::dropFlagTransfers() {
  analyse();
  computeLiveness();
  bool Changed = false;
  for (MachineBasicBlock &MBB : *MF)
    for (auto It = MBB.begin(); It != MBB.end();) {
      MachineInstr &Tax = *It++;
      if (It == MBB.end() || Tax.getOpcode() != W65816::TAX ||
          It->getOpcode() != W65816::TXA || modeM(Tax) != W16 ||
          modeX(Tax) != W16 || &Tax == &MBB.front())
        continue;
      MachineInstr &Txa = *It;
      auto After = std::next(It);
      StringRef Before = name(*std::prev(Tax.getIterator()));
      if (!startsWithAny(Before, {"ANDi16imm", "ORAi16imm", "EORi16imm",
                                  "AND_", "ORA_", "EOR_", "LDA_"}) ||
          (liveBefore(MBB, After) & 2u))
        continue;
      keepAlive(Tax, W65816::A);
      It = After;
      Txa.eraseFromParent();
      Tax.eraseFromParent();
      Changed = true;
    }
  return Changed;
}

bool W65816FarPtrStageReuse::foldEmptyFlagSaves() {
  bool Changed = false;
  auto nextReal = [](MachineBasicBlock &MBB, MachineBasicBlock::iterator It) {
    while (It != MBB.end() && It->isDebugInstr())
      ++It;
    return It;
  };
  auto xDeadFrom = [&](MachineBasicBlock &MBB, MachineBasicBlock::iterator It) {
    for (; It != MBB.end(); ++It) {
      if (It->isDebugInstr())
        continue;
      Effects E = effects(*It, W16);
      if (E.UseX)
        return false;
      if (E.DefX)
        return true;
    }
    for (MachineBasicBlock *Succ : MBB.successors())
      if (Succ->isLiveIn(W65816::X))
        return false;
    return true;
  };
  for (MachineBasicBlock &MBB : *MF) {
    for (auto It = MBB.begin(); It != MBB.end();) {
      MachineInstr &MI = *It++;
      unsigned Opc = MI.getOpcode();
      if (Opc != W65816::PHP && Opc != W65816::TAX && Opc != W65816::PHA)
        continue;
      auto Next = nextReal(MBB, It);
      if (Next == MBB.end())
        continue;
      if (Opc == W65816::PHP && Next->getOpcode() == W65816::PLP) {
        It = std::next(Next);
        Next->eraseFromParent();
        MI.eraseFromParent();
        Changed = true;
        continue;
      }
      // The same for A, where N / Z already are A's.
      if (Opc == W65816::PHA && Next->getOpcode() == W65816::PLA &&
          MI.getIterator() != MBB.begin()) {
        auto Prev = std::prev(MI.getIterator());
        if (Prev->getOpcode() == W65816::LDA_DP ||
            Prev->getOpcode() == W65816::LDA_StackRel) {
          It = std::next(Next);
          Next->eraseFromParent();
          MI.eraseFromParent();
          Changed = true;
        }
        continue;
      }
      if (Opc != W65816::TAX || Next->getOpcode() != W65816::CPX_Imm16 ||
          !Next->getOperand(0).isImm() || !xDeadFrom(MBB, std::next(Next)))
        continue;
      BuildMI(MBB, Next, Next->getDebugLoc(), TII->get(W65816::CMP_Imm16))
          .addImm(Next->getOperand(0).getImm())
          .addReg(W65816::A, RegState::Implicit)
          .addReg(W65816::P, RegState::ImplicitDefine);
      It = std::next(Next);
      Next->eraseFromParent();
      MI.eraseFromParent();
      Changed = true;
    }
  }
  return Changed;
}

// Nothing from It on reads the carry before it is set again.
bool W65816FarPtrStageReuse::carryDeadFrom(
    MachineBasicBlock &Start, MachineBasicBlock::iterator From) const {
  SmallPtrSet<MachineBasicBlock *, 8> Seen;
  SmallVector<std::pair<MachineBasicBlock *, MachineBasicBlock::iterator>, 8>
      Work = {{&Start, From}};
  while (!Work.empty()) {
    auto [MBB, It] = Work.pop_back_val();
    bool Set = false;
    int64_t Imm = 0;
    for (; It != MBB->end() && !Set; ++It) {
      if (It->isDebugInstr() || It->isMetaInstruction())
        continue;
      StringRef N = name(*It);
      if (It->isCall() || It->isReturn() ||
          startsWithAny(N, {"CLC", "SEC", "CMP", "CPX", "CPY", "ASL_A",
                            "ASLA16", "LSR_A", "LSRA16", "PLP",
                            // These begin with a CLC, SEC or ASL.
                            "ADCi16imm", "SBCi16imm", "SRA15A", "SRL15A"}))
        Set = true;
      else if (!startsWithAny(N, {"LDA_", "LDX_", "LDY_", "STA_", "STX_",
                                  "STY_", "STZ_", "TAX", "TXA", "TAY", "TYA",
                                  "INA", "DEA", "INX", "INY", "DEX", "DEY",
                                  "INC_DP", "DEC_DP", "PHA", "PLA", "PHX",
                                  "PLX", "PHY", "PLY", "AND_", "ORA_", "EOR_",
                                  "BRA", "BMI", "BPL", "BEQ", "BNE",
                                  "LDAi16imm", "LDXi16imm", "ANDi16imm",
                                  "ORAi16imm", "EORi16imm",
                                  "INC_HI_IF_CARRY_DP", "TSC",
                                  "DEC_HI_IF_BORROW_DP"}) &&
               !(N == "SEP" || N == "REP" ? firstImm(*It, Imm) && !(Imm & 1)
                                          : false))
        return false;
    }
    if (Set)
      continue;
    for (MachineBasicBlock *Succ : MBB->successors())
      if (Seen.insert(Succ).second)
        Work.push_back({Succ, Succ->begin()});
  }
  return true;
}

// A value that is compared and also kept bounces off X, and the difference
// off a scratch word:
//
//     tax ; sec ; sbc M ; sta D ; txa ; sta K ; lda D
//
// A holds the value before the subtraction already, so it can be kept there
// and then:
//
//     sta K ; sec ; sbc M ; sta D
//
// (runRound drops the store to D if nothing reads it).  C and V are the
// subtraction's either way, and N / Z the difference's.  X must be free
// after, and K must not overlap M or D.
//
// EORVS (bvc ; eor #$8000) leaves N as the sign of A on both ways through, so
// a `cmp #0` between it and BMI / BPL does nothing either.
bool W65816FarPtrStageReuse::foldSavedCompare() {
  bool Changed = false;
  computeLiveness();
  auto next = [](MachineInstr *MI) -> MachineInstr * {
    MachineBasicBlock::iterator It = std::next(MI->getIterator());
    while (It != MI->getParent()->end() && It->isDebugInstr())
      ++It;
    return It == MI->getParent()->end() ? nullptr : &*It;
  };
  // A word in the direct page or on the stack: which, and where.
  auto word = [&](const MachineInstr &MI, bool &DP, int64_t &Off) {
    StringRef N = name(MI);
    DP = isDPDirect(N);
    return (DP || isStackRel(N)) && firstImm(MI, Off);
  };
  auto xDeadAfter = [&](MachineInstr &MI) {
    MachineBasicBlock &MBB = *MI.getParent();
    for (auto It = std::next(MI.getIterator()); It != MBB.end(); ++It) {
      if (It->isDebugInstr() || It->isMetaInstruction())
        continue;
      Effects E = effects(*It, modeM(*It));
      if (E.UseX)
        return false;
      if (E.DefX)
        return true;
    }
    auto Out = LiveOut.find(&MBB);
    return Out != LiveOut.end() && !(Out->second & 2);
  };
  for (MachineBasicBlock &MBB : *MF) {
    SmallVector<MachineInstr *, 8> Doomed;
    for (MachineInstr &MI : MBB) {
      if (MI.getOpcode() == W65816::EORVS) {
        MachineInstr *Cmp = next(&MI);
        MachineInstr *Br = Cmp ? next(Cmp) : nullptr;
        int64_t K;
        if (!Br || (Cmp->getOpcode() != W65816::CMP_Imm16 &&
                    Cmp->getOpcode() != W65816::CMPi16imm))
          continue;
        auto Imm = find_if(Cmp->operands(),
                           [](const MachineOperand &MO) { return MO.isImm(); });
        K = Imm == Cmp->operands_end() ? -1 : Imm->getImm();
        if (K != 0 ||
            (Br->getOpcode() != W65816::BMI &&
             Br->getOpcode() != W65816::BPL) ||
            !carryDeadFrom(MBB, Br->getIterator()))
          continue;
        // N must be A's where the BVC jumps over the EOR, too.
        MachineBasicBlock::iterator Set = MI.getIterator();
        do {
          if (Set == MBB.begin())
            break;
          --Set;
        } while (Set->isDebugInstr() || name(*Set).starts_with("STA_"));
        if (!startsWithAny(name(*Set), {"SBC", "LDA_"}))
          continue;
        for (MachineOperand &MO : MI.all_defs())
          MO.setIsDead(false);
        Doomed.push_back(Cmp);
        continue;
      }
      if (MI.getOpcode() != W65816::TAX || modeM(MI) != W16)
        continue;
      MachineInstr *Sec = next(&MI);
      MachineInstr *Sbc = Sec ? next(Sec) : nullptr;
      MachineInstr *StD = Sbc ? next(Sbc) : nullptr;
      MachineInstr *Txa = StD ? next(StD) : nullptr;
      MachineInstr *StK = Txa ? next(Txa) : nullptr;
      MachineInstr *LdD = StK ? next(StK) : nullptr;
      if (!LdD || Sec->getOpcode() != W65816::SEC ||
          !name(*Sbc).starts_with("SBC") ||
          (StD->getOpcode() != W65816::STA_DP &&
           StD->getOpcode() != W65816::STA_StackRel) ||
          Txa->getOpcode() != W65816::TXA ||
          (StK->getOpcode() != W65816::STA_DP &&
           StK->getOpcode() != W65816::STA_StackRel) ||
          (LdD->getOpcode() != W65816::LDA_DP &&
           LdD->getOpcode() != W65816::LDA_StackRel))
        continue;
      bool DPm, DPd, DPk, DPl;
      int64_t M, D, K, L;
      if (!word(*Sbc, DPm, M) || !word(*StD, DPd, D) || !word(*StK, DPk, K) ||
          !word(*LdD, DPl, L) || DPd != DPl || D != L)
        continue;
      auto overlap = [](bool DPa, int64_t A, bool DPb, int64_t B) {
        return DPa == DPb && A < B + 2 && B < A + 2;
      };
      if (overlap(DPk, K, DPm, M) || overlap(DPk, K, DPd, D) ||
          !xDeadAfter(*LdD))
        continue;
      StK->moveBefore(Sec);
      Doomed.append({&MI, Txa, LdD});
    }
    for (MachineInstr *MI : Doomed)
      MI->eraseFromParent();
    Changed |= !Doomed.empty();
  }
  return Changed;
}

FunctionPass *llvm::createW65816FarPtrStageReuse() {
  return new W65816FarPtrStageReuse();
}
