//===-- W65816MCAsmInfo.h - W65816 asm properties --------------*- C++ -*--===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file contains the declaration of the W65816MCAsmInfo class.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_TARGET_W65816_MCTARGETDESC_W65816MCASMINFO_H
#define LLVM_LIB_TARGET_W65816_MCTARGETDESC_W65816MCASMINFO_H

#include "llvm/MC/MCAsmInfoELF.h"

namespace llvm {
class Triple;

class MCSpecifierExpr;

namespace W65816 {
// S_Bank: `#^expr`, the bank byte of an address.
// S_BankBase: `>^sym+k`, the long address k within the bank that holds sym.
enum Specifier : uint16_t { S_None = 0, S_Bank, S_BankBase };
} // namespace W65816

class W65816MCAsmInfo : public MCAsmInfoELF {
  void anchor() override;

public:
  explicit W65816MCAsmInfo(const Triple &TT);
  void printSpecifierExpr(raw_ostream &OS,
                          const MCSpecifierExpr &Expr) const override;
};

} // namespace llvm

#endif
