#pragma once

#include "execution/codegen/code_builder.hpp"
#include "execution/codegen/values/value.hpp"
#include "shared/error/exception.hpp"

#include <llvm/IR/BasicBlock.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/Module.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>

namespace db7::execution {

class Codegen {
private:
  llvm::Module &module_;
  CodeBuilder builder_;
  std::unordered_map<std::string, IRValue> strings_; // one global per distinct string

  // The function that contains the builder's current insert point.
  llvm::Function *CurrentFunction() {
    IRBlock block = builder_.CurrentBlock();
    DB7_ASSERT(block != nullptr, "no insert point: call BeginFunction first");
    return block->getParent();
  }

public:
  explicit Codegen(llvm::Module &mod) : module_(mod), builder_(mod.getContext()) {}

  CodeBuilder &CodeBuilder() { return builder_; }

  template <class R, class... Args>
  llvm::Function *BeginFunction(std::string_view name) {
    auto *fn = llvm::Function::Create(builder_.FunctionType<R, Args...>(),
                                      llvm::Function::ExternalLinkage, name, &module_);
    builder_.SetInsertPoint(llvm::BasicBlock::Create(module_.getContext(), "entry", fn));
    return fn;
  }

  // New empty block, appended to the function being generated.
  IRBlock CreateBlock(std::string_view name = "") {
    return llvm::BasicBlock::Create(module_.getContext(), name, CurrentFunction());
  }

  // Declare a C++ runtime function so generated code can call it.
  // R and Args must match the real function's signature exactly.
  template <class R, class... Args>
  IRCallee DeclareExtern(std::string_view name) {
    return module_.getOrInsertFunction(name, builder_.FunctionType<R, Args...>());
  }

  // Constant string, deduplicated within this module.
  IRValue StringConstant(std::string_view s) {
    auto [it, inserted] = strings_.try_emplace(std::string(s), nullptr);
    if (inserted) it->second = builder_.GlobalString(s);
    return it->second;
  }

  // Emits:  if (cond) db7_raise(message, code);
  void RaiseIf(Value<bool> cond, std::string_view message, shared::ErrorCode code) {
    IRBlock raise = CreateBlock("raise");
    IRBlock cont = CreateBlock("cont");
    builder_.CondBr(cond.ir(), raise, cont, /*unlikely=*/true);

    builder_.SetInsertPoint(raise);
    IRCallee fn = DeclareExtern<void, const char *, int32_t>("db7_raise");
    builder_.Call(fn,
                  {StringConstant(message), builder_.Const<int32_t>(static_cast<int32_t>(code))});
    builder_.Unreachable();

    builder_.SetInsertPoint(cont); // code generation continues on the normal path
  }
};

} // namespace db7::execution