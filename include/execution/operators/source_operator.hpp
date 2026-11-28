#pragma once

#include "execution/operators/operator_base.hpp"

namespace db7::execution {
class SourceOperator final : public OperatorBase {
private:
public:
  static constexpr OperatorType kType = SOURCE;
  SourceOperator() : OperatorBase(kType) {}
  ~SourceOperator() = default;

  void Generate(ExecutionContext &context, GenCallback callback) override {
    // emit for every row
    // emit tuple at i-th slot
    callback(context);
    // end for
  }
};
} // namespace db7::execution