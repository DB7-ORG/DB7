#pragma once

#include "execution/codegen/code_builder.hpp"

#include <llvm/IR/Function.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>

namespace db7::execution {

class Codegen {
private:
  llvm::LLVMContext &context_;
  llvm::Module &module_;
  CodeBuilder builder_;
  llvm::Function *fn_;

public:
  Codegen(llvm::LLVMContext &ctx, llvm::Module &mod)
      : context_(ctx), module_(mod), builder_(ctx), fn_(nullptr) {
    (void)context_;
    (void)module_;
    (void)fn_;
  }

  CodeBuilder &CodeBuilder() { return builder_; }
};
} // namespace db7::execution