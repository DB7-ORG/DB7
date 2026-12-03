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

#ifndef NDB7DEBUG
#include <llvm/IR/Verifier.h>
#endif

namespace db7::execution {

class Codegen {
private:
  llvm::Module &module_;
  CodeBuilder builder_;
  std::unordered_map<std::string, IRValue> strings_; // one global per distinct string
  std::map<std::tuple<IRFunction, std::string, int32_t>, IRBlock> raise_blocks_;
  std::vector<IRBlock> cold_blocks_;

  // The function that contains the builder's current insert point.
  IRFunction CurrentFunction() {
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
    cold_blocks_.push_back(raise);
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
  IRFunction BeginFunction(std::string_view name) {
    auto *fn = llvm::Function::Create(builder_.FunctionType<R, Args...>(),
                                      llvm::Function::ExternalLinkage, name, &module_);
    builder_.SetInsertPoint(llvm::BasicBlock::Create(module_.getContext(), "entry", fn));
    return fn;
  }

  IRFunction BeginFunction(llvm::FunctionType *type, std::string_view name) {
    auto *fn = llvm::Function::Create(type, llvm::Function::ExternalLinkage, name, &module_);
    builder_.SetInsertPoint(llvm::BasicBlock::Create(module_.getContext(), "entry", fn));
    return fn;
  }

  void EndFunction() {
    IRFunction fn = CurrentFunction();
    DB7_ASSERT(Terminated(), "function not finished: emit Ret/RetVoid before EndFunction");

    // error paths go to the end, in creation order, so the hot code falls straight through
    for (IRBlock b : cold_blocks_)
      if (b->getParent() == fn) b->moveAfter(&fn->back());
    std::erase_if(cold_blocks_, [&](IRBlock b) { return b->getParent() == fn; });

#ifndef NDB7DEBUG
    if (llvm::verifyFunction(*fn, &llvm::errs()))
      throw std::runtime_error("generated function " + fn->getName().str() + " is invalid");
#endif
    // emitting anything now is a bug, and CurrentFunction() will catch it
    builder_.ClearInsertPoint();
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

  /**
   * THROW HELPERS
   */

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
    cold_blocks_.push_back(check);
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

  /**
   * IF HELPERS
   */

  // True if the current block already ends in a terminator (br, ret, unreachable),
  // e.g. because a branch body always raises.
  bool Terminated() { return builder_.CurrentBlock()->getTerminator() != nullptr; }

  // if (cond) { then_fn(); } else { else_fn(); }
  template <class Then, class Else>
  void If(Value<bool> cond, Then &&then_fn, Else &&else_fn) {
    IRBlock then_bb = CreateBlock("if.then");
    IRBlock else_bb = CreateBlock("if.else");
    IRBlock merge = CreateBlock("if.end");
    builder_.CondBr(cond.ir(), then_bb, else_bb);

    builder_.SetInsertPoint(then_bb);
    then_fn();
    if (!Terminated()) builder_.Br(merge);

    builder_.SetInsertPoint(else_bb);
    else_fn();
    if (!Terminated()) builder_.Br(merge);

    builder_.SetInsertPoint(merge);
  }

  // if (cond) { then_fn(); }
  template <class Then>
  void If(Value<bool> cond, Then &&then_fn) {
    IRBlock then_bb = CreateBlock("if.then");
    IRBlock merge = CreateBlock("if.end");
    builder_.CondBr(cond.ir(), then_bb, merge);

    builder_.SetInsertPoint(then_bb);
    then_fn();
    if (!Terminated()) builder_.Br(merge);

    builder_.SetInsertPoint(merge);
  }

  // for (T i = begin; i < end; ++i) body(i);
  // Rotated form: one test before the loop, then one conditional branch per iteration.
  template <Integer T, class Body>
  void For(Value<T> begin, Value<T> end, Body &&body) {
    IRFunction fn = CurrentFunction();
    IRBlock pre = builder_.CurrentBlock();
    IRBlock body_bb = CreateBlock("for.body");
    IRBlock exit = CreateBlock("for.exit");
    builder_.CondBr((begin < end).ir(), body_bb, exit); // skip the loop if empty

    builder_.SetInsertPoint(body_bb);
    IRValue phi = builder_.Phi(builder_.Type<T>());
    Value<T> i(builder_, phi);
    body(i);

    if (!Terminated()) {
      Value<T> next = i + T(1);
      IRBlock latch = builder_.CurrentBlock(); // body may have created blocks
      builder_.CondBr((next < end).ir(), body_bb, exit);
      builder_.AddIncoming(phi, next.ir(), latch);
    }
    builder_.AddIncoming(phi, begin.ir(), pre);

    exit->moveAfter(&fn->back()); // keep the loop's blocks together
    builder_.SetInsertPoint(exit);
  }
};

} // namespace db7::execution