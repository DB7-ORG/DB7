#pragma once

#include "execution/codegen/code_builder.hpp"
#include "execution/codegen/values/value.hpp"
#include "shared/error/error_code.hpp"

#include <llvm/IR/BasicBlock.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/Module.h>

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>

namespace db7::execution {

class Codegen {
private:
  llvm::Module &module_;
  CodeBuilder builder_;
  std::unordered_map<std::string, IRValue> strings_; // one global per distinct string
  std::map<std::tuple<llvm::Function *, std::string, int32_t>, IRBlock> raise_blocks_;

  // The function that contains the builder's current insert point.
  llvm::Function *CurrentFunction() {
    IRBlock block = builder_.CurrentBlock();
    DB7_ASSERT(block != nullptr, "no insert point: call BeginFunction first");
    return block->getParent();
  }

  IRBlock RaiseBlock(std::string_view message, shared::ErrorCode code) {
    auto key = std::make_tuple(CurrentFunction(), std::string(message), static_cast<int32_t>(code));
    auto [it, inserted] = raise_blocks_.try_emplace(std::move(key), nullptr);
    if (!inserted) return it->second;

    IRBlock resume = builder_.CurrentBlock(); // not terminated yet, so we can come back to its end
    IRBlock raise = CreateBlock("raise");
    builder_.SetInsertPoint(raise);
    IRCallee fn = DeclareExtern<void, const char *, int32_t>("db7_raise");
    builder_.Call(fn,
                  {StringConstant(message), builder_.Const<int32_t>(static_cast<int32_t>(code))});
    builder_.Unreachable();
    builder_.SetInsertPoint(resume);
    return it->second = raise;
  }

public:
  explicit Codegen(llvm::Module &mod) : module_(mod), builder_(mod.getContext()) {}

  CodeBuilder &Builder() { return builder_; }

  template <class R, class... Args>
  llvm::Function *BeginFunction(std::string_view name) {
    auto *fn = llvm::Function::Create(builder_.FunctionType<R, Args...>(),
                                      llvm::Function::ExternalLinkage, name, &module_);
    builder_.SetInsertPoint(llvm::BasicBlock::Create(module_.getContext(), "entry", fn));
    return fn;
  }

  llvm::Function *BeginFunction(llvm::FunctionType *type, std::string_view name) {
    auto *fn = llvm::Function::Create(type, llvm::Function::ExternalLinkage, name, &module_);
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
    IRBlock raise = RaiseBlock(message, code);
    IRBlock cont = CreateBlock("cont");
    builder_.CondBr(cond.ir(), raise, cont, /*unlikely=*/true);
    builder_.SetInsertPoint(cont);
  }

  // if (cond && !unless) raise. The hot path tests only `cond`;
  // `unless` is checked on the cold path after `cond` fired.
  void RaiseIfUnless(Value<bool> cond, Value<bool> unless, std::string_view message,
                     shared::ErrorCode code) {
    if (auto *c = llvm::dyn_cast<llvm::ConstantInt>(cond.ir()); c && c->isZero()) return;
    IRBlock check = CreateBlock("raise.check");
    IRBlock cont = CreateBlock("cont");
    builder_.CondBr(cond.ir(), check, cont, /*unlikely=*/true);

    builder_.SetInsertPoint(check);
    IRBlock raise = RaiseBlock(message, code); // shared block from before
    builder_.CondBr(unless.ir(), cont, raise);

    builder_.SetInsertPoint(cont);
  }

  void RaiseIfNotNull(Value<bool> cond, const std::optional<Value<bool>> &null,
                      std::string_view message, shared::ErrorCode code) {
    if (null)
      RaiseIfUnless(cond, *null, message, code);
    else
      RaiseIf(cond, message, code);
  }
};

} // namespace db7::execution