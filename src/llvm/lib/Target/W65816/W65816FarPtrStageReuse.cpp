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
//   4. delete stack-temporary stores that nothing in the function reads --
//      only when the stack pointer is tracked everywhere and no stack
//      address escapes (TSC/TSX used for anything but SP arithmetic).
// Rounds repeat until nothing changes, since each step exposes the next
// (a deleted staging leaves the value spill/reload around it adjacent).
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
#include "W65816Subtarget.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/PostOrderIterator.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallVector.h"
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

// The IMG direct-page words ($C0..$CE, then $D0..$DE: one run of memory).
constexpr unsigned ImgLow = 0xC0;
constexpr unsigned ImgHigh = 0xDE;

// Liveness bit set: 1 A, 2 X, 4 Y, 8 N/Z.
constexpr unsigned LiveAll = 15;

// RTL / RTS: a return whose implicit uses are exactly what the caller reads.
static bool isPlainReturn(const MachineInstr &MI) {
  return MI.getOpcode() == W65816::RTL || MI.getOpcode() == W65816::RTS;
}

// Dataflow state carried across blocks: the three registers, DP word facts
// and the M / X widths.  Stack-slot facts stay inside a block.
struct FlowState {
  bool Top = true;          // not reached yet
  SymId A = 0, X = 0, Y = 0;
  std::map<unsigned, SymId> DP;
  Width M = WUnknown, XW = WUnknown;

  bool operator==(const FlowState &O) const {
    return Top == O.Top && A == O.A && X == O.X && Y == O.Y && DP == O.DP &&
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
  bool deleteDead();
  bool deleteDeadStackStores();
  bool redirectToHomes();
  unsigned stageReads(const MachineInstr &MI) const;
  unsigned stageDefs(const MachineInstr &MI) const;
  bool foldEmptyFlagSaves();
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
  if (N == "ALLOCAfi") {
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
  // N/Z.  The i32 carry / borrow pseudos branch on Z (bne inside).
  bool CarryPseudo =
      startsWithAny(N, {"INC_HI_IF_CARRY", "DEC_HI_IF_BORROW"});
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
  auto copyReg = [&](SymId &Dst, SymId Src, bool Ok) {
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
  if (N == "ALLOCAfi") {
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
  if (changesA(N) || MI.modifiesRegister(W65816::A, nullptr))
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
    } else if (isThroughPointer(N)) {
      // Through a pointer or an absolute address: never the DP page.
      C.SR.clear();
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
  return R;
}

void W65816FarPtrStageReuse::analyse() {
  RedundantStores.clear();
  RedundantLoads.clear();
  Redirects.clear();
  ModeAt.clear();

  DenseMap<MachineBasicBlock *, FlowState> In, Out;
  ReversePostOrderTraversal<MachineFunction *> RPOT(MF);
  MachineBasicBlock *Entry = &MF->front();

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
      BlockCtx C;
      for (MachineInstr &MI : *MBB)
        transfer(MI, S, C, false);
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
    BlockCtx C;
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

  auto walk = [&](function_ref<bool(MachineInstr &, const bool *)> Kill) {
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
      }))
    Changed = true;
  RedundantLoads.clear();

  // Phase 3.
  if (walk([&](MachineInstr &MI, const bool *Live) {
        int Dst = pureDest(name(MI));
        return Dst >= 0 && !Live[3] && !Live[Dst];
      }))
    Changed = true;
  return Changed;
}

// Stack-temporary stores nothing reads.  Needs the stack pointer tracked at
// every instruction (relative to function entry) and no stack address
// escaping; otherwise it does nothing.
bool W65816FarPtrStageReuse::deleteDeadStackStores() {
  DenseMap<MachineBasicBlock *, int> EntrySP;
  DenseMap<MachineInstr *, int> KeyAt;  // normalised offset per SR access
  ReversePostOrderTraversal<MachineFunction *> RPOT(MF);
  EntrySP[&MF->front()] = 0;

  for (MachineBasicBlock *MBB : RPOT) {
    auto It = EntrySP.find(MBB);
    if (It == EntrySP.end())
      continue;  // reached only by back edges; checked below
    int SP = It->second;
    bool ASP = false;
    int ASPDelta = 0;
    int8_t Carry = -1;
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
      if (N == "ALLOCAfi")
        return false;  // a stack address is formed
      if (isStackRel(N) || N.ends_with("StackRelIndY")) {
        if (!HasImm)
          return false;
        KeyAt[&MI] = (int)Imm - SP;
      }
      // SP-derived A may only feed SP arithmetic and TCS.
      if (ASP) {
        bool SPUse = N == "CLC" || N == "SEC" || N == "TCS" ||
                     N == "ADC_Imm16" || N == "ADCi16imm" ||
                     N == "SBC_Imm16" || N == "SBCi16imm";
        if (!SPUse) {
          Effects E = effects(MI, M);
          if (E.UseA)
            return false;  // a stack address escapes
          if (E.DefA)
            ASP = false;
        }
      }
      if (N == "TSC") {
        ASP = true;
        ASPDelta = SP;
        continue;
      }
      if (N == "TSX" || N == "TXS")
        return false;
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
        ASP = false;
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
      if (Bytes < 0)
        return false;
      if (N.starts_with("PH") || N.starts_with("PE") || N.starts_with("PUSH"))
        SP += Bytes;
      else if (N.starts_with("PL"))
        SP -= Bytes;
      if (N == "REP" || N == "SEP" || N == "PLP")
        Carry = -1;
      if (!N.starts_with("PH") && !N.starts_with("PL") &&
          effects(MI, M).DefNZ)
        Carry = -1;
    }
    for (MachineBasicBlock *S : MBB->successors()) {
      auto SIt = EntrySP.find(S);
      if (SIt == EntrySP.end())
        EntrySP[S] = SP;
      else if (SIt->second != SP)
        return false;
    }
  }
  // Every reachable block got an entry SP (back edges agree, checked
  // above); blocks never reached are ignored.

  // Count reads per normalised byte.
  DenseMap<int, unsigned> Reads;
  for (auto &KV : KeyAt) {
    MachineInstr *MI = KV.first;
    StringRef N = name(*MI);
    if (N == "STA_StackRel")
      continue;
    // Loads, ALU operands, (sr,S),Y pointers and anything unknown on the
    // stack: all reads, two bytes to be safe.
    Reads[KV.second] += 1;
    Reads[KV.second + 1] += 1;
  }
  bool Changed = false;
  for (auto &KV : KeyAt) {
    MachineInstr *MI = KV.first;
    if (name(*MI) != "STA_StackRel")
      continue;
    Width M = modeM(*MI);
    if (M == WUnknown)
      continue;
    int Bytes = M == W16 ? 2 : 1;
    bool Read = false;
    for (int B = 0; B < Bytes; ++B)
      if (Reads.count(KV.second + B))
        Read = true;
    if (Read)
      continue;
    // Local frame slots normalise to offsets <= 0 (S + 1 .. S + frame
    // size after the prologue's TCS); above them sit the return address
    // and the incoming arguments, which the caller may read back.
    if (KV.second > 0)
      continue;
    MI->eraseFromParent();
    Changed = true;
  }
  return Changed;
}

bool W65816FarPtrStageReuse::runRound() {
  analyse();
  bool Changed = deleteDead();
  if (Changed)
    analyse();  // ModeAt must describe the surviving instructions
  if (deleteDeadStackStores())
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
  if (MI.isInlineAsm())
    return 3;
  if (MI.isReturn())
    return isPlainReturn(MI) ? 0 : 3;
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
      return 0;
  if (!isKnownFamily(N))
    return 3;
  if (stageDefs(MI) || !N.contains("_DP"))
    return 0;
  if (isDPIndexed(N))
    return 3;
  int64_t Imm = 0;
  if (!firstImm(MI, Imm))
    return 3;
  int64_t Len = N.contains("_DPIndLong") ? 3 : 2;
  unsigned R = 0;
  if (Imm < StageLo + 2 && Imm + Len > StageLo)
    R |= 1;
  if (Imm < StageBank + 2 && Imm + Len > StageBank)
    R |= 2;
  return R;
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
  bool Changed = false;
  for (unsigned Round = 0; Round < 6; ++Round) {
    if (!runRound())
      break;
    Changed = true;
  }
  Changed |= foldEmptyFlagSaves();
  return Changed;
}

// W65816StackSlotCleanup keeps a branch's flags alive across the loads
// between its compare and the branch with PHP / PLP or, when X is free,
// with `TAX ... CPX #k` in place of the CMP #k.  Once this pass (or
// StackRelToImg before it) has deleted every one of those loads, what is
// left is a no-op PHP ; PLP (7 cycles) or a TAX ; CPX #k that CMP #k does
// in 3, when nothing reads X after it.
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
      if (Opc != W65816::PHP && Opc != W65816::TAX)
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

FunctionPass *llvm::createW65816FarPtrStageReuse() {
  return new W65816FarPtrStageReuse();
}
