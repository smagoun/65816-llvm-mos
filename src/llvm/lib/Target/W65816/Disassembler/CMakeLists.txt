add_llvm_component_library(LLVMW65816Disassembler
  W65816Disassembler.cpp

  LINK_COMPONENTS
  MCDisassembler
  Support
  TargetParser
  W65816Desc
  W65816Info

  ADD_TO_COMPONENT
  W65816
  )
