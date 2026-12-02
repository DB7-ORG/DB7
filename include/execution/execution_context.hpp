#pragma once

#include "execution/codegen/codegen.hpp"
#include "execution/codegen/expression_compiler.hpp"

namespace db7::execution {

struct ExecutionContext {
  ColumnsMap cols_map_;
  Codegen codegen_;

  ExecutionContext(llvm::Module &mod) : codegen_(mod) {}
};
} // namespace db7::execution