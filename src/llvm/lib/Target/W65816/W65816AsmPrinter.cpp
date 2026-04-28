//===-- W65816AsmPrinter.cpp - W65816 LLVM assembly writer ----------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Skeleton assembly printer.  The MCInst lowering path is wired up but no
// target-specific operand formatting is implemented yet.
//
//===----------------------------------------------------------------------===//

#include "MCTargetDesc/W65816InstPrinter.h"
#include "W65816MCInstLower.h"
#include "W65816TargetMachine.h"
#include "TargetInfo/W65816TargetInfo.h"
#include "llvm/CodeGen/AsmPrinter.h"
#include "llvm/CodeGen/MachineInstr.h"
#include "llvm/MC/MCInst.h"
#include "llvm/MC/MCStreamer.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Support/Compiler.h"

using namespace llvm;

#define DEBUG_TYPE "asm-printer"

namespace {

class W65816AsmPrinter : public AsmPrinter {
public:
  W65816AsmPrinter(TargetMachine &TM, std::unique_ptr<MCStreamer> Streamer)
      : AsmPrinter(TM, std::move(Streamer), ID) {}

  StringRef getPassName() const override { return "W65816 Assembly Printer"; }

  void emitInstruction(const MachineInstr *MI) override;

  static char ID;
};

} // end anonymous namespace

// Convert a single MachineOperand to an MCOperand using the standard
// rules (register / immediate / global / external / etc.).  Used by
// pseudo expansion to lift symbolic operands; mirrors the per-operand
// path in W65816MCInstLower::Lower.
static MCOperand lowerOperand(const MachineOperand &MO,
                              W65816MCInstLower &Lower) {
  switch (MO.getType()) {
  case MachineOperand::MO_Register:
    return MCOperand::createReg(MO.getReg());
  case MachineOperand::MO_Immediate:
    return MCOperand::createImm(MO.getImm());
  case MachineOperand::MO_GlobalAddress:
    return Lower.LowerSymbolOperand(MO, Lower.GetGlobalAddressSymbol(MO));
  case MachineOperand::MO_ExternalSymbol:
    return Lower.LowerSymbolOperand(MO, Lower.GetExternalSymbolSymbol(MO));
  case MachineOperand::MO_BlockAddress:
    return Lower.LowerSymbolOperand(MO, Lower.GetBlockAddressSymbol(MO));
  case MachineOperand::MO_JumpTableIndex:
    return Lower.LowerSymbolOperand(MO, Lower.GetJumpTableSymbol(MO));
  case MachineOperand::MO_ConstantPoolIndex:
    return Lower.LowerSymbolOperand(MO, Lower.GetConstantPoolIndexSymbol(MO));
  default:
    llvm_unreachable("W65816: unsupported operand type in pseudo lower");
  }
}

void W65816AsmPrinter::emitInstruction(const MachineInstr *MI) {
  W65816_MC::verifyInstructionPredicates(MI->getOpcode(),
                                         getSubtargetInfo().getFeatureBits());

  W65816MCInstLower MCInstLowering(OutContext, *this);

  // Expand codegen pseudos into their MC-layer realisations.  Keep this
  // switch in sync with the pseudo defs at the bottom of
  // W65816InstrInfo.td.  All single-output pseudos here have operand
  // layout (outs $dst, ins $value); we drop $dst (it lives implicitly in
  // A) and lift $value into the MC instruction's single source operand.
  switch (MI->getOpcode()) {
  default:
    break;
  case W65816::LDXi16imm: {
    MCInst Ldx;
    Ldx.setOpcode(W65816::LDX_Imm16);
    Ldx.addOperand(lowerOperand(MI->getOperand(1), MCInstLowering));
    EmitToStreamer(*OutStreamer, Ldx);
    return;
  }
  case W65816::LDAi16imm: {
    MCInst Lda;
    Lda.setOpcode(W65816::LDA_Imm16);
    Lda.addOperand(lowerOperand(MI->getOperand(1), MCInstLowering));
    EmitToStreamer(*OutStreamer, Lda);
    return;
  }
  case W65816::LDAi8imm: {
    MCInst Lda;
    Lda.setOpcode(W65816::LDA_Imm8);
    int64_t Val = MI->getOperand(1).getImm() & 0xFF;
    Lda.addOperand(MCOperand::createImm(Val));
    EmitToStreamer(*OutStreamer, Lda);
    return;
  }
  case W65816::LDAabs: {
    MCInst Lda;
    Lda.setOpcode(W65816::LDA_Abs);
    Lda.addOperand(lowerOperand(MI->getOperand(1), MCInstLowering));
    EmitToStreamer(*OutStreamer, Lda);
    return;
  }
  case W65816::STAabs: {
    // STAabs is (outs), (ins Acc16:$src, addr:$addr).  The MC STA_Abs
    // takes only $addr; $src lives in the implicit A.
    MCInst Sta;
    Sta.setOpcode(W65816::STA_Abs);
    Sta.addOperand(lowerOperand(MI->getOperand(1), MCInstLowering));
    EmitToStreamer(*OutStreamer, Sta);
    return;
  }
  case W65816::ADCi16imm:
  case W65816::SBCi16imm: {
    bool IsSub = MI->getOpcode() == W65816::SBCi16imm;
    MCInst Carry;
    Carry.setOpcode(IsSub ? W65816::SEC : W65816::CLC);
    EmitToStreamer(*OutStreamer, Carry);

    MCInst Op;
    Op.setOpcode(IsSub ? W65816::SBC_Imm16 : W65816::ADC_Imm16);
    Op.addOperand(lowerOperand(MI->getOperand(2), MCInstLowering));
    EmitToStreamer(*OutStreamer, Op);
    return;
  }
  case W65816::ADCEi16imm:
  case W65816::SBCEi16imm: {
    // Chained ADC/SBC: no CLC/SEC prefix — the carry/borrow from the
    // previous addc/adde/subc/sube is already in P.  See ADCi16imm
    // comment in W65816InstrInfo.td.
    bool IsSub = MI->getOpcode() == W65816::SBCEi16imm;
    MCInst Op;
    Op.setOpcode(IsSub ? W65816::SBC_Imm16 : W65816::ADC_Imm16);
    Op.addOperand(lowerOperand(MI->getOperand(2), MCInstLowering));
    EmitToStreamer(*OutStreamer, Op);
    return;
  }
  case W65816::ADCi8imm:
  case W65816::SBCi8imm: {
    bool IsSub = MI->getOpcode() == W65816::SBCi8imm;
    MCInst Carry;
    Carry.setOpcode(IsSub ? W65816::SEC : W65816::CLC);
    EmitToStreamer(*OutStreamer, Carry);
    MCInst Op;
    Op.setOpcode(IsSub ? W65816::SBC_Imm8 : W65816::ADC_Imm8);
    int64_t Val = MI->getOperand(2).getImm() & 0xFF;
    Op.addOperand(MCOperand::createImm(Val));
    EmitToStreamer(*OutStreamer, Op);
    return;
  }
  case W65816::ANDi8imm:
  case W65816::ORAi8imm:
  case W65816::EORi8imm: {
    MCInst Op;
    unsigned mc = 0;
    switch (MI->getOpcode()) {
    case W65816::ANDi8imm: mc = W65816::AND_Imm8; break;
    case W65816::ORAi8imm: mc = W65816::ORA_Imm8; break;
    case W65816::EORi8imm: mc = W65816::EOR_Imm8; break;
    }
    Op.setOpcode(mc);
    // Mask to 8 bits so the printer doesn't show the sign-extended
    // i8 value as a wider hex literal (e.g. -16 → 0xFFF0); the
    // encoder only takes the low byte anyway.
    int64_t Val = MI->getOperand(2).getImm() & 0xFF;
    Op.addOperand(MCOperand::createImm(Val));
    EmitToStreamer(*OutStreamer, Op);
    return;
  }
  case W65816::LDA8abs: {
    MCInst Lda;
    Lda.setOpcode(W65816::LDA_Abs);
    Lda.addOperand(lowerOperand(MI->getOperand(1), MCInstLowering));
    EmitToStreamer(*OutStreamer, Lda);
    return;
  }
  case W65816::STA8abs: {
    MCInst Sta;
    Sta.setOpcode(W65816::STA_Abs);
    Sta.addOperand(lowerOperand(MI->getOperand(1), MCInstLowering));
    EmitToStreamer(*OutStreamer, Sta);
    return;
  }
  case W65816::ADCabs:
  case W65816::SBCabs: {
    bool IsSub = MI->getOpcode() == W65816::SBCabs;
    MCInst Carry;
    Carry.setOpcode(IsSub ? W65816::SEC : W65816::CLC);
    EmitToStreamer(*OutStreamer, Carry);

    MCInst Op;
    Op.setOpcode(IsSub ? W65816::SBC_Abs : W65816::ADC_Abs);
    Op.addOperand(lowerOperand(MI->getOperand(2), MCInstLowering));
    EmitToStreamer(*OutStreamer, Op);
    return;
  }
  case W65816::ADCEabs:
  case W65816::SBCEabs: {
    // Chained variant — no CLC/SEC prefix.
    bool IsSub = MI->getOpcode() == W65816::SBCEabs;
    MCInst Op;
    Op.setOpcode(IsSub ? W65816::SBC_Abs : W65816::ADC_Abs);
    Op.addOperand(lowerOperand(MI->getOperand(2), MCInstLowering));
    EmitToStreamer(*OutStreamer, Op);
    return;
  }
  case W65816::CMPi16imm: {
    // CMPi16imm has (outs), (ins Acc16:$lhs, i16imm:$rhs); MC needs only
    // the immediate.
    MCInst Cmp;
    Cmp.setOpcode(W65816::CMP_Imm16);
    Cmp.addOperand(lowerOperand(MI->getOperand(1), MCInstLowering));
    EmitToStreamer(*OutStreamer, Cmp);
    return;
  }
  case W65816::CMPi8imm: {
    MCInst Cmp;
    Cmp.setOpcode(W65816::CMP_Imm8);
    int64_t Val = MI->getOperand(1).getImm() & 0xFF;
    Cmp.addOperand(MCOperand::createImm(Val));
    EmitToStreamer(*OutStreamer, Cmp);
    return;
  }
  case W65816::CMPabs: {
    MCInst Cmp;
    Cmp.setOpcode(W65816::CMP_Abs);
    Cmp.addOperand(lowerOperand(MI->getOperand(1), MCInstLowering));
    EmitToStreamer(*OutStreamer, Cmp);
    return;
  }
  // Bitwise immediate / memory pseudos: simple opcode swap, no carry
  // prefix.  Operand 0 = $dst (output, tied), 1 = $src (use), 2 = imm/addr.
  case W65816::ANDi16imm:
  case W65816::ORAi16imm:
  case W65816::EORi16imm: {
    MCInst Op;
    unsigned mc = 0;
    switch (MI->getOpcode()) {
    case W65816::ANDi16imm: mc = W65816::AND_Imm16; break;
    case W65816::ORAi16imm: mc = W65816::ORA_Imm16; break;
    case W65816::EORi16imm: mc = W65816::EOR_Imm16; break;
    }
    Op.setOpcode(mc);
    Op.addOperand(lowerOperand(MI->getOperand(2), MCInstLowering));
    EmitToStreamer(*OutStreamer, Op);
    return;
  }
  case W65816::ANDabs:
  case W65816::ORAabs:
  case W65816::EORabs: {
    MCInst Op;
    unsigned mc = 0;
    switch (MI->getOpcode()) {
    case W65816::ANDabs: mc = W65816::AND_Abs; break;
    case W65816::ORAabs: mc = W65816::ORA_Abs; break;
    case W65816::EORabs: mc = W65816::EOR_Abs; break;
    }
    Op.setOpcode(mc);
    Op.addOperand(lowerOperand(MI->getOperand(2), MCInstLowering));
    EmitToStreamer(*OutStreamer, Op);
    return;
  }
  case W65816::JSLpseudo: {
    MCInst Jsl;
    Jsl.setOpcode(W65816::JSL_Long);
    Jsl.addOperand(lowerOperand(MI->getOperand(0), MCInstLowering));
    EmitToStreamer(*OutStreamer, Jsl);
    return;
  }
  case W65816::PUSH16: {
    MCInst Pha;
    Pha.setOpcode(W65816::PHA);
    EmitToStreamer(*OutStreamer, Pha);
    return;
  }
  case W65816::PUSH16X: {
    MCInst Phx;
    Phx.setOpcode(W65816::PHX);
    EmitToStreamer(*OutStreamer, Phx);
    return;
  }
  case W65816::ASLA16: {
    MCInst Asl;
    Asl.setOpcode(W65816::ASL_A);
    EmitToStreamer(*OutStreamer, Asl);
    return;
  }
  case W65816::LSRA16:
  case W65816::LSRA8: {
    MCInst Lsr;
    Lsr.setOpcode(W65816::LSR_A);
    EmitToStreamer(*OutStreamer, Lsr);
    return;
  }
  case W65816::ASLA8: {
    MCInst Asl;
    Asl.setOpcode(W65816::ASL_A);
    EmitToStreamer(*OutStreamer, Asl);
    return;
  }
  case W65816::ASRA16: {
    // PHA ; ASL A (sets carry from sign bit) ; PLA ; ROR A
    MCInst pha;  pha.setOpcode(W65816::PHA);  EmitToStreamer(*OutStreamer, pha);
    MCInst asl;  asl.setOpcode(W65816::ASL_A); EmitToStreamer(*OutStreamer, asl);
    MCInst pla;  pla.setOpcode(W65816::PLA);  EmitToStreamer(*OutStreamer, pla);
    MCInst ror;  ror.setOpcode(W65816::ROR_A); EmitToStreamer(*OutStreamer, ror);
    return;
  }
  case W65816::XBA16: {
    MCInst Xba;
    Xba.setOpcode(W65816::XBA);
    EmitToStreamer(*OutStreamer, Xba);
    return;
  }
  case W65816::INA_PSEUDO: {
    MCInst In;
    In.setOpcode(W65816::INA);
    EmitToStreamer(*OutStreamer, In);
    return;
  }
  case W65816::DEA_PSEUDO:
  case W65816::DEA_PSEUDO8: {
    MCInst De;
    De.setOpcode(W65816::DEA);
    EmitToStreamer(*OutStreamer, De);
    return;
  }
  case W65816::INA_PSEUDO8: {
    MCInst In;
    In.setOpcode(W65816::INA);
    EmitToStreamer(*OutStreamer, In);
    return;
  }
  case W65816::NEGA16: {
    // EOR #$FFFF; INC A.
    MCInst Eor;
    Eor.setOpcode(W65816::EOR_Imm16);
    Eor.addOperand(MCOperand::createImm(0xFFFF));
    EmitToStreamer(*OutStreamer, Eor);
    MCInst Inc;
    Inc.setOpcode(W65816::INA);
    EmitToStreamer(*OutStreamer, Inc);
    return;
  }
  case W65816::NEGC16: {
    // (subc 0, x) — lo half of multi-precision negate.
    // EOR #$FFFF; CLC; ADC #1.  C-out = 1 iff result = 0 (i.e. x was 0),
    // matching SBC's "no borrow" convention.
    MCInst Eor;
    Eor.setOpcode(W65816::EOR_Imm16);
    Eor.addOperand(MCOperand::createImm(0xFFFF));
    EmitToStreamer(*OutStreamer, Eor);
    MCInst Clc;
    Clc.setOpcode(W65816::CLC);
    EmitToStreamer(*OutStreamer, Clc);
    MCInst Adc;
    Adc.setOpcode(W65816::ADC_Imm16);
    Adc.addOperand(MCOperand::createImm(1));
    EmitToStreamer(*OutStreamer, Adc);
    return;
  }
  case W65816::SRL15A: {
    // ASL A; LDA #0; ROL A — extract bit 15 to bit 0.
    MCInst Asl;
    Asl.setOpcode(W65816::ASL_A);
    EmitToStreamer(*OutStreamer, Asl);
    MCInst Lda;
    Lda.setOpcode(W65816::LDA_Imm16);
    Lda.addOperand(MCOperand::createImm(0));
    EmitToStreamer(*OutStreamer, Lda);
    MCInst Rol;
    Rol.setOpcode(W65816::ROL_A);
    EmitToStreamer(*OutStreamer, Rol);
    return;
  }
  case W65816::SHL15A: {
    // LSR A; LDA #0; ROR A — move bit 0 to bit 15.
    MCInst Lsr;
    Lsr.setOpcode(W65816::LSR_A);
    EmitToStreamer(*OutStreamer, Lsr);
    MCInst Lda;
    Lda.setOpcode(W65816::LDA_Imm16);
    Lda.addOperand(MCOperand::createImm(0));
    EmitToStreamer(*OutStreamer, Lda);
    MCInst Ror;
    Ror.setOpcode(W65816::ROR_A);
    EmitToStreamer(*OutStreamer, Ror);
    return;
  }
  case W65816::SRL8A: {
    // XBA; AND #$00FF — high byte to low byte, zero high.
    MCInst Xba;
    Xba.setOpcode(W65816::XBA);
    EmitToStreamer(*OutStreamer, Xba);
    MCInst And;
    And.setOpcode(W65816::AND_Imm16);
    And.addOperand(MCOperand::createImm(0x00FF));
    EmitToStreamer(*OutStreamer, And);
    return;
  }
  case W65816::SHL8A: {
    // XBA; AND #$FF00 — low byte to high byte, zero low.
    MCInst Xba;
    Xba.setOpcode(W65816::XBA);
    EmitToStreamer(*OutStreamer, Xba);
    MCInst And;
    And.setOpcode(W65816::AND_Imm16);
    And.addOperand(MCOperand::createImm(0xFF00));
    EmitToStreamer(*OutStreamer, And);
    return;
  }
  case W65816::SRA15A: {
    // ASL A; LDA #0; ADC #-1; EOR #-1 — sign-fill from bit 15.
    // ASL: C = bit 15 of input (the sign).
    // LDA #0: A = 0, C unchanged.
    // ADC #-1: A = 0 + (-1) + C = -1 + C.  If C=1 (neg): A = 0; if
    //   C=0 (pos): A = -1.  Inverted from what we want.
    // EOR #-1: flip bits — A = -1 (neg) or 0 (pos), correct.
    MCInst Asl;
    Asl.setOpcode(W65816::ASL_A);
    EmitToStreamer(*OutStreamer, Asl);
    MCInst Lda;
    Lda.setOpcode(W65816::LDA_Imm16);
    Lda.addOperand(MCOperand::createImm(0));
    EmitToStreamer(*OutStreamer, Lda);
    MCInst Adc;
    Adc.setOpcode(W65816::ADC_Imm16);
    Adc.addOperand(MCOperand::createImm(0xFFFF));
    EmitToStreamer(*OutStreamer, Adc);
    MCInst Eor;
    Eor.setOpcode(W65816::EOR_Imm16);
    Eor.addOperand(MCOperand::createImm(0xFFFF));
    EmitToStreamer(*OutStreamer, Eor);
    return;
  }
  case W65816::NEGE16: {
    // (sube 0, x) — hi half of multi-precision negate.
    // EOR #$FFFF; ADC #0.  Carry-in from the previous subc/sube is
    // already in P; ADC #0 propagates it as ~x + C, which matches
    // 0 - x - !C in two's complement.
    MCInst Eor;
    Eor.setOpcode(W65816::EOR_Imm16);
    Eor.addOperand(MCOperand::createImm(0xFFFF));
    EmitToStreamer(*OutStreamer, Eor);
    MCInst Adc;
    Adc.setOpcode(W65816::ADC_Imm16);
    Adc.addOperand(MCOperand::createImm(0));
    EmitToStreamer(*OutStreamer, Adc);
    return;
  }
  }

  MCInst TmpInst;
  MCInstLowering.Lower(MI, TmpInst);
  EmitToStreamer(*OutStreamer, TmpInst);
}

char W65816AsmPrinter::ID = 0;

INITIALIZE_PASS(W65816AsmPrinter, "w65816-asm-printer",
                "W65816 Assembly Printer", false, false)

extern "C" LLVM_ABI LLVM_EXTERNAL_VISIBILITY void
LLVMInitializeW65816AsmPrinter() {
  RegisterAsmPrinter<W65816AsmPrinter> X(getTheW65816Target());
}
