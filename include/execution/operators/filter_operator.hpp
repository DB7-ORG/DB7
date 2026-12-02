#pragma once

#include "execution/operators/operator_base.hpp"
#include "parser/expressions/abstract_expression.hpp"
#include <memory>

namespace db7::execution {
class FilterOperator final : public OperatorBase {
private:
  std::unique_ptr<OperatorBase> child_;
  const parser::AbstractExpression &pred_;

  static void AddUsedColumns(const parser::AbstractExpression &node, ExecutionContext &context) {
    if (node.GetExpressionType() == parser::ExpressionType::COLUMN_VALUE) {
      auto &col_val = static_cast<const parser::ColumnValueExpression &>(node);
      ColumnBinding bound(col_val.GetTableAlias().GetSerialNo(), col_val.GetColumnOid());
      context.cols_map_.try_emplace(bound, SqlValue(col_val.GetReturnValueType()));
    }
    for (size_t i = 0; i < node.GetChildrenSize(); i++) AddUsedColumns(node, context);
  }

public:
  static constexpr OperatorType kType = FILTER;
  FilterOperator(const parser::AbstractExpression &pred, std::vector<ColumnBinding> used_columns)
      : OperatorBase(kType), pred_(pred) {}
  ~FilterOperator() = default;

  void Generate(ExecutionContext &context, GenCallback callback) override {

    child_->Generate(context, [&](ExecutionContext &ctx) {
      AddUsedColumns(pred_, ctx);
      // emit if and pred condition
      callback(ctx);
      // emit end if
    });
  }
};
} // namespace db7::execution