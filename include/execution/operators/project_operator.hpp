#pragma once

#include "execution/operators/operator_base.hpp"
#include "parser/expressions/abstract_expression.hpp"
#include <memory>

namespace db7::execution {

class ProjectOperator final : public OperatorBase {
private:
  std::unique_ptr<OperatorBase> child_;
  std::vector<ManagedPointer<parser::AbstractExpression>> proj_exprs_;

public:
  static constexpr OperatorType kType = PROJECTION;
  ProjectOperator(std::vector<ManagedPointer<parser::AbstractExpression>> proj_exprs)
      : OperatorBase(kType), proj_exprs_(std::move(proj_exprs)) {}
  ~ProjectOperator() = default;

  void Generate(ExecutionContext &context, GenCallback callback) override {
    for (const auto pred : proj_exprs_) { context.AddExpressionColumns(*pred); }

    child_->Generate(context, [&](ExecutionContext &ctx) {
      for (const auto pred : proj_exprs_) {
        SqlValue res = ctx.ExprCompiler().Compile(*pred, Ctx::Value);
        // TODO do something w results
        (void)res;
      }
      callback(ctx);
    });
  }
};
} // namespace db7::execution