#pragma once

#include "execution/operators/operator_base.hpp"
#include <memory>

namespace db7::execution {
class FilterOperator final : public OperatorBase {
private:
  std::unique_ptr<OperatorBase> child_;
  void *pred_;

public:
  static constexpr OperatorType kType = FILTER;
  FilterOperator() : OperatorBase(kType) {}
  ~FilterOperator() = default;

  void Generate(ExecutionContext &context, GenCallback callback) override {
    // scan pred for used columns and append to context
    (void)pred_;

    child_->Generate(context, [&](ExecutionContext &ctx) {
      // emit if and pred condition
      callback(ctx);
      // emit end if
    });
  }
};
} // namespace db7::execution