#pragma once

#include "execution/debugger/instruction_ids.hpp"
#include "execution/execution_common.hpp"

#include <llvm/IR/BasicBlock.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Intrinsics.h>
#include <llvm/IR/MDBuilder.h>
#include <llvm/IR/Module.h>

#include <array>
#include <cstdint>
#include <type_traits>

namespace db7::execution {

template <class>
inline constexpr bool kAlwaysFalse = false;

// The only LLVM-specific names outside this file. Swap these (and the
// method bodies below) to retarget to a different IR.
using IRValue = llvm::Value *;
using IRType = llvm::Type *;
using IRBlock = llvm::BasicBlock *;
using IRFunction = llvm::Function *;
using IRCallee = llvm::FunctionCallee;

// Untyped emission layer. It knows nothing about signedness or C++ semantics;
// the typed Value<T> layer picks the right method (SDiv vs UDiv, ...).
class CodeBuilder {
private:
#ifndef NDB7DEBUG
  // Debug: every instruction gets an ID (db7 debugger)
  llvm::IRBuilder<llvm::ConstantFolder, llvm::IRBuilderCallbackInserter> builder_;
#else
  llvm::IRBuilder<> builder_;
#endif

public:
#ifndef NDB7DEBUG
  explicit CodeBuilder(llvm::LLVMContext &ctx)
      : builder_(ctx, llvm::ConstantFolder(),
                 llvm::IRBuilderCallbackInserter([](llvm::Instruction *i) { TagInstruction(i); })) {
  }
#else
  explicit CodeBuilder(llvm::LLVMContext &ctx) : builder_(ctx) {}
#endif

  // The callback captures `this`: a copied or moved CodeBuilder would call into the old one.
  CodeBuilder(const CodeBuilder &) = delete;
  CodeBuilder &operator=(const CodeBuilder &) = delete;

  // ---------------------------------------------------------------- types
  template <class T>
  IRType Type() {
    auto &b = builder_;
    if constexpr (std::is_same_v<T, void>)
      return b.getVoidTy();
    else if constexpr (std::is_same_v<T, bool>)
      return b.getInt1Ty();
    else if constexpr (std::is_same_v<T, __int128>)
      return b.getInt128Ty();
    else if constexpr (std::is_pointer_v<T>)
      return b.getPtrTy(); // opaque pointers
    else if constexpr (std::is_integral_v<T>)
      return b.getIntNTy(sizeof(T) * 8);
    else if constexpr (std::is_same_v<T, float>)
      return b.getFloatTy();
    else if constexpr (std::is_same_v<T, double>)
      return b.getDoubleTy();
    else
      static_assert(kAlwaysFalse<T>, "Type<T>: unsupported type");
  }

  template <class R, class... Args>
  llvm::FunctionType *FunctionType() {
    std::array<IRType, sizeof...(Args)> params{Type<Args>()...};
    return llvm::FunctionType::get(Type<R>(), params, /*isVarArg=*/false);
  }

  // ------------------------------------------------------------ constants
  template <class T>
  IRValue Const(T c) {
    if constexpr (std::is_same_v<T, bool>)
      return builder_.getInt1(c);
    else if constexpr (std::is_same_v<T, __int128>) {
      uint64_t words[2] = {static_cast<uint64_t>(c), static_cast<uint64_t>(c >> 64)};
      return llvm::ConstantInt::get(Type<T>(), llvm::APInt(128, words));
    } else if constexpr (std::is_integral_v<T>)
      return llvm::ConstantInt::get(Type<T>(), static_cast<uint64_t>(c),
                                    /*isSigned=*/std::is_signed_v<T>);
    else if constexpr (std::is_floating_point_v<T>)
      return llvm::ConstantFP::get(Type<T>(), static_cast<double>(c));
    else
      static_assert(kAlwaysFalse<T>, "Const<T>: unsupported type");
  }

  IRValue Null() { return llvm::ConstantPointerNull::get(builder_.getPtrTy()); }

  // --------------------------------------------------- integer arithmetic
  IRValue Add(IRValue a, IRValue b) { return builder_.CreateAdd(a, b); }
  IRValue Sub(IRValue a, IRValue b) { return builder_.CreateSub(a, b); }
  IRValue Mul(IRValue a, IRValue b) { return builder_.CreateMul(a, b); }
  IRValue SDiv(IRValue a, IRValue b) { return builder_.CreateSDiv(a, b); }
  IRValue UDiv(IRValue a, IRValue b) { return builder_.CreateUDiv(a, b); }
  IRValue SRem(IRValue a, IRValue b) { return builder_.CreateSRem(a, b); }
  IRValue URem(IRValue a, IRValue b) { return builder_.CreateURem(a, b); }
  IRValue Neg(IRValue a) { return builder_.CreateNeg(a); }

  // ----------------------------------------------------- float arithmetic
  IRValue FAdd(IRValue a, IRValue b) { return builder_.CreateFAdd(a, b); }
  IRValue FSub(IRValue a, IRValue b) { return builder_.CreateFSub(a, b); }
  IRValue FMul(IRValue a, IRValue b) { return builder_.CreateFMul(a, b); }
  IRValue FDiv(IRValue a, IRValue b) { return builder_.CreateFDiv(a, b); }
  IRValue FRem(IRValue a, IRValue b) { return builder_.CreateFRem(a, b); }
  IRValue FNeg(IRValue a) { return builder_.CreateFNeg(a); }

  // -------------------------------------------------------------- bitwise
  IRValue And(IRValue a, IRValue b) { return builder_.CreateAnd(a, b); }
  IRValue Or(IRValue a, IRValue b) { return builder_.CreateOr(a, b); }
  IRValue Xor(IRValue a, IRValue b) { return builder_.CreateXor(a, b); }
  IRValue Not(IRValue a) { return builder_.CreateNot(a); }
  IRValue Shl(IRValue a, IRValue b) { return builder_.CreateShl(a, b); }
  IRValue LShr(IRValue a, IRValue b) { return builder_.CreateLShr(a, b); }
  IRValue AShr(IRValue a, IRValue b) { return builder_.CreateAShr(a, b); }

  // ------------------------------------------------------ integer compare
  IRValue ICmpEQ(IRValue a, IRValue b) { return builder_.CreateICmpEQ(a, b); }
  IRValue ICmpNE(IRValue a, IRValue b) { return builder_.CreateICmpNE(a, b); }
  IRValue ICmpSLT(IRValue a, IRValue b) { return builder_.CreateICmpSLT(a, b); }
  IRValue ICmpSLE(IRValue a, IRValue b) { return builder_.CreateICmpSLE(a, b); }
  IRValue ICmpSGT(IRValue a, IRValue b) { return builder_.CreateICmpSGT(a, b); }
  IRValue ICmpSGE(IRValue a, IRValue b) { return builder_.CreateICmpSGE(a, b); }
  IRValue ICmpULT(IRValue a, IRValue b) { return builder_.CreateICmpULT(a, b); }
  IRValue ICmpULE(IRValue a, IRValue b) { return builder_.CreateICmpULE(a, b); }
  IRValue ICmpUGT(IRValue a, IRValue b) { return builder_.CreateICmpUGT(a, b); }
  IRValue ICmpUGE(IRValue a, IRValue b) { return builder_.CreateICmpUGE(a, b); }

  // -------------------------------------------------------- float compare
  // Ordered (false if either is NaN), except UNE (true if either is NaN).
  // That matches C++: NaN == NaN is false, NaN != NaN is true.
  IRValue FCmpOEQ(IRValue a, IRValue b) { return builder_.CreateFCmpOEQ(a, b); }
  IRValue FCmpUNE(IRValue a, IRValue b) { return builder_.CreateFCmpUNE(a, b); }
  IRValue FCmpOLT(IRValue a, IRValue b) { return builder_.CreateFCmpOLT(a, b); }
  IRValue FCmpOLE(IRValue a, IRValue b) { return builder_.CreateFCmpOLE(a, b); }
  IRValue FCmpOGT(IRValue a, IRValue b) { return builder_.CreateFCmpOGT(a, b); }
  IRValue FCmpOGE(IRValue a, IRValue b) { return builder_.CreateFCmpOGE(a, b); }

  // ---------------------------------------------------------------- casts
  IRValue Trunc(IRValue v, IRType to) { return builder_.CreateTrunc(v, to); }
  IRValue ZExt(IRValue v, IRType to) { return builder_.CreateZExt(v, to); }
  IRValue SExt(IRValue v, IRType to) { return builder_.CreateSExt(v, to); }
  IRValue FPTrunc(IRValue v, IRType to) { return builder_.CreateFPTrunc(v, to); }
  IRValue FPExt(IRValue v, IRType to) { return builder_.CreateFPExt(v, to); }
  IRValue SIToFP(IRValue v, IRType to) { return builder_.CreateSIToFP(v, to); }
  IRValue UIToFP(IRValue v, IRType to) { return builder_.CreateUIToFP(v, to); }
  IRValue FPToSI(IRValue v, IRType to) { return builder_.CreateFPToSI(v, to); }
  IRValue FPToUI(IRValue v, IRType to) { return builder_.CreateFPToUI(v, to); }
  IRValue PtrToInt(IRValue v, IRType to) { return builder_.CreatePtrToInt(v, to); }
  IRValue IntToPtr(IRValue v, IRType to) { return builder_.CreateIntToPtr(v, to); }
  IRValue Bitcast(IRValue v, IRType to) { return builder_.CreateBitCast(v, to); }

  IRValue Select(IRValue cond, IRValue a, IRValue b) { return builder_.CreateSelect(cond, a, b); }

  // --------------------------------------------------------------- memory
  IRValue Load(IRType type, IRValue ptr) { return builder_.CreateLoad(type, ptr); }
  void Store(IRValue value, IRValue ptr) { builder_.CreateStore(value, ptr); }

  // &((elem*)ptr)[index]
  IRValue GEP(IRType elem, IRValue ptr, IRValue index) {
    return builder_.CreateGEP(elem, ptr, index);
  }
  // &((Struct*)ptr)->field_<index>
  IRValue StructGEP(IRType structType, IRValue ptr, unsigned index) {
    return builder_.CreateStructGEP(structType, ptr, index);
  }

  // --------------------------------------------------------- control flow

  void Br(IRBlock target) { builder_.CreateBr(target); }
  // `unlikely = true` tells LLVM the `then` side is rarely taken (error paths),
  // so it lays out the hot path as the fall-through.
  void CondBr(IRValue cond, IRBlock then, IRBlock otherwise, bool unlikely = false) {
    llvm::MDNode *weights = nullptr;
    if (unlikely) {
      llvm::MDBuilder md(builder_.getContext());
      weights = md.createBranchWeights(1, 1u << 20);
    }
    builder_.CreateCondBr(cond, then, otherwise, weights);
  }
  void Ret(IRValue v) { builder_.CreateRet(v); }
  void RetVoid() { builder_.CreateRetVoid(); }
  void Unreachable() { builder_.CreateUnreachable(); }

  IRValue Phi(IRType type, unsigned reserved = 2) { return builder_.CreatePHI(type, reserved); }
  void AddIncoming(IRValue phi, IRValue value, IRBlock from) {
    llvm::cast<llvm::PHINode>(phi)->addIncoming(value, from);
  }

  IRBlock CurrentBlock() { return builder_.GetInsertBlock(); }
  void SetInsertPoint(IRBlock b) { builder_.SetInsertPoint(b); }
  void ClearInsertPoint() { builder_.ClearInsertionPoint(); }

  // ------------------------------------------------------------ overflow arythmetic
  // Each returns {result, overflowed}.
private:
  std::pair<IRValue, IRValue> WithOverflow(llvm::Intrinsic::ID id, IRValue a, IRValue b) {
    IRValue pair = builder_.CreateBinaryIntrinsic(id, a, b); // returns {iN, i1}
    return {builder_.CreateExtractValue(pair, 0), builder_.CreateExtractValue(pair, 1)};
  }

public:
  std::pair<IRValue, IRValue> AddWithOverflow(IRValue a, IRValue b, bool isSigned) {
    return WithOverflow(
        isSigned ? llvm::Intrinsic::sadd_with_overflow : llvm::Intrinsic::uadd_with_overflow, a, b);
  }
  std::pair<IRValue, IRValue> SubWithOverflow(IRValue a, IRValue b, bool isSigned) {
    return WithOverflow(
        isSigned ? llvm::Intrinsic::ssub_with_overflow : llvm::Intrinsic::usub_with_overflow, a, b);
  }
  std::pair<IRValue, IRValue> MulWithOverflow(IRValue a, IRValue b, bool isSigned) {
    return WithOverflow(
        isSigned ? llvm::Intrinsic::smul_with_overflow : llvm::Intrinsic::umul_with_overflow, a, b);
  }
  // ------------------------------------------------------------ global

  IRValue GlobalString(std::string_view s) { return builder_.CreateGlobalString(s); }

  // ------------------------------------------------------------ function call

  IRValue Call(IRCallee f, std::initializer_list<IRValue> args) {
    return builder_.CreateCall(f, llvm::ArrayRef<IRValue>(args.begin(), args.end()));
  }

  // ------------------------------------------------------------ round float

  IRValue RoundEven(IRValue x) {
    return builder_.CreateUnaryIntrinsic(llvm::Intrinsic::roundeven, x);
  }
};

} // namespace db7::execution