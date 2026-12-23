#pragma once

#include "parser/expression_defs.hpp"
#include "parser/expressions/aggregate_expression.hpp"

namespace db7::parser {
class ExpressionUtil {
public:
  static bool ContainsAggregate(ManagedPointer<AbstractExpression> expr) {
    if (IsAggregateExpression(expr->GetExpressionType())) return true;
    for (const auto &child : expr->GetChildren()) {
      if (ContainsAggregate(child)) return true;
    }
    return false;
  }

  static void GetAggregateExprs(std::vector<ManagedPointer<AggregateExpression>> *aggr_exprs,
                                ManagedPointer<AbstractExpression> expr) {
    if (ExpressionUtil::IsAggregateExpression(expr->GetExpressionType())) {
      auto aggr_expr = expr.CastManagedPointerTo<AggregateExpression>();
      aggr_exprs->push_back(aggr_expr);
    } else {
      for (const auto &child : expr->GetChildren()) GetAggregateExprs(aggr_exprs, child);
    }
  }

  static bool IsAggregateExpression(ManagedPointer<AbstractExpression> expr) {
    return IsAggregateExpression(expr->GetExpressionType());
  }

  static bool IsAggregateExpression(ExpressionType type) {
    switch (type) {
    case ExpressionType::AGGREGATE_COUNT:
    case ExpressionType::AGGREGATE_SUM:
    case ExpressionType::AGGREGATE_MIN:
    case ExpressionType::AGGREGATE_MAX:
    case ExpressionType::AGGREGATE_AVG:
    case ExpressionType::AGGREGATE_TOP_K:
    case ExpressionType::AGGREGATE_HISTOGRAM: return true;
    default: return false;
    }
  }
};
} // namespace db7::parser