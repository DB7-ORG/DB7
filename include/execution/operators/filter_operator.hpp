#pragma once

#include "execution/operators/operator_base.hpp"
#include "parser/expressions/abstract_expression.hpp"
#include <memory>

namespace db7::execution {
class FilterOperator final : public OperatorBase {
private:
  std::unique_ptr<OperatorBase> child_;
  const parser::AbstractExpression &pred_;

public:
  static constexpr OperatorType kType = FILTER;
  FilterOperator(const parser::AbstractExpression &pred) : OperatorBase(kType), pred_(pred) {}
  ~FilterOperator() = default;

  void Generate(ExecutionContext &context, GenCallback callback) override {
    context.AddExpressionColumns(pred_);

    child_->Generate(context, [&](ExecutionContext &ctx) {
      SqlValue cond = ctx.ExprCompiler().Compile(pred_, Ctx::Condition);
      Value<bool> cond_pass = Operators::IsTrue(ctx.Codegen().Builder(), cond);
      ctx.Codegen().If(cond_pass, [&] { callback(ctx); });
    });
  }
};
} // namespace db7::execution