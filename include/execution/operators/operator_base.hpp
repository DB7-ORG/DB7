#pragma once

#include "execution/execution_context.hpp"

#include <llvm/ADT/STLFunctionalExtras.h>

namespace db7::execution {

using GenCallback = llvm::function_ref<void(ExecutionContext &)>;

enum OperatorType { PRINT, SOURCE, PROJECTION, FILTER, JOIN };

class OperatorBase {
protected:
  OperatorType type_;

public:
  explicit OperatorBase(OperatorType type) : type_(type) {}
  virtual ~OperatorBase() = default;

  virtual void Generate(ExecutionContext &context, GenCallback callback) = 0;

  OperatorType GetType() const { return type_; }

  template <class T>
  T &Cast() {
    DB7_ASSERT(type_ == T::kType, "Invalid source local state cast");
    return static_cast<T &>(*this);
  }
  template <class T>
  const T &Cast() const {
    DB7_ASSERT(type_ == T::kType, "Invalid source local state cast");
    return static_cast<const T &>(*this);
  }
};
} // namespace db7::execution