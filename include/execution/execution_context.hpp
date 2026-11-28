#pragma once

#include "execution/codegen/codegen.hpp"

#include <vector>

namespace db7::execution {
struct ExecutionContext {
  std::vector<void *> cols_;
  Codegen codegen_;

  ExecutionContext(llvm::LLVMContext &ctx, llvm::Module &mod) : codegen_(ctx, mod) {}
};
} // namespace db7::execution