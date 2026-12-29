#pragma once

#include "parser/expression_util.hpp"
#include "parser/expressions/case_expression.hpp"
#include "parser/expressions/column_value_expression.hpp"
#include "parser/expressions/subquery_expression.hpp"
#include "parser/select_statement.hpp"
#include "parser/table_ref.hpp"
#include "shared/error/error_code.hpp"
#include "shared/error/exception.hpp"

#include <algorithm>
#include <fmt/format.h>
#include <vector>

namespace db7::binder {

// Checks that a grouped query uses ungrouped columns only inside aggregates.
// Call it once per SELECT, after everything in it is bound.
//
// "level" is the depth of the SELECT an expression is written in. It starts at the depth of the
// checked query and grows by one for each subquery we walk into.
class GroupingChecker {
  using Expr = ManagedPointer<parser::AbstractExpression>;

public:
  // Whether the query has groups: from GROUP BY, or one big group because it uses an aggregate.
  static bool IsGrouped(const ManagedPointer<parser::SelectStatement> node, const int depth) {
    if (node->GetSelectGroupBy() != nullptr) return true;
    const auto exprs = SelectAndOrderBy(node);
    return std::any_of(exprs.begin(), exprs.end(),
                       [&](const auto &expr) { return ContainsAggregate(expr, depth); });
  }

  static void Check(const ManagedPointer<parser::SelectStatement> node, const int depth) {
    if (!IsGrouped(node, depth)) return;

    GroupingChecker checker(depth);
    std::vector<Expr> exprs = SelectAndOrderBy(node);
    if (const auto group_by = node->GetSelectGroupBy(); group_by != nullptr) {
      for (const auto &key : group_by->GetColumns()) checker.keys_.emplace_back(key);
      if (group_by->GetHaving() != nullptr) exprs.emplace_back(group_by->GetHaving());
    }
    for (const auto &expr : exprs) checker.CheckExpression(expr, depth);
  }

  // For WHERE, ON and GROUP BY, which can't use aggregates of their own query. The ones that belong
  // to an outer query are fine there, and the ones written in a subquery can still be ours.
  static bool ContainsAggregate(const Expr expr, const int depth) {
    return GroupingChecker(depth).HasAggregate(expr, depth);
  }

  // The same for a whole FROM, with its subqueries.
  static bool ContainsAggregate(const ManagedPointer<parser::TableRef> table, const int depth) {
    const GroupingChecker checker(depth);
    bool found = false;
    ForEachExpression(table, depth, [&](const Expr expr, const int level) {
      found = found || checker.HasAggregate(expr, level);
    });
    return found;
  }

private:
  explicit GroupingChecker(const int depth) : depth_(depth) {}

  void CheckExpression(const Expr expr, const int level) const {
    const bool is_column = expr->GetExpressionType() == parser::ExpressionType::COLUMN_VALUE;

    // Like Postgres: inside a subquery only plain columns can match a key, not a key like age + 1.
    if (level == depth_ || is_column) {
      for (const auto &key : keys_) {
        if (expr->EqualsIgnoringAlias(*key)) return;
      }
    }
    if (IsOurAggregate(expr, level)) {
      // handles nested agregates count(count(*)) -> error
      ForEachChild(expr, level, [&](const Expr child, const int l) {
        if (HasAggregate(child, l)) {
          throw BINDER_EXCEPTION("aggregate function calls cannot be nested",
                                 ErrorCode::ERRCODE_GROUPING_ERROR);
        }
      });
      return;
    }

    if (is_column) {
      if (expr->GetDepth() != depth_) return; // belongs to an outer query or to a subquery
      const auto name = expr.CastManagedPointerTo<parser::ColumnValueExpression>()->GetColumnName();
      throw BINDER_EXCEPTION(
          level == depth_
              ? fmt::format("column \"{}\" must appear in the GROUP BY clause or be used in an "
                            "aggregate function",
                            name.GetIdentifierName())
              : fmt::format("subquery uses ungrouped column \"{}\" from outer query",
                            name.GetIdentifierName()),
          ErrorCode::ERRCODE_GROUPING_ERROR);
    }
    ForEachChild(expr, level, [&](const Expr child, const int l) { CheckExpression(child, l); });
  }

  bool HasAggregate(const Expr expr, const int level) const {
    if (IsOurAggregate(expr, level)) return true;
    bool found = false;
    ForEachChild(expr, level,
                 [&](const Expr child, const int l) { found = found || HasAggregate(child, l); });
    return found;
  }

  // An aggregate belongs to the query of its deepest column, or to the query it's written in if it
  // has no columns, like count(*). In SELECT (SELECT sum(u.age)) FROM users u it's the outer one.
  bool IsOurAggregate(const Expr expr, const int level) const {
    if (!parser::ExpressionUtil::IsAggregateExpression(expr->GetExpressionType())) return false;
    int deepest = -1;
    FindDeepestColumn(expr, level, level, &deepest);
    return (deepest == -1 ? level : deepest) == depth_;
  }

  static void FindDeepestColumn(const Expr expr, const int level, const int max_depth,
                                int *deepest) {
    if (expr->GetExpressionType() == parser::ExpressionType::COLUMN_VALUE &&
        expr->GetDepth() <= max_depth) {
      *deepest = std::max(*deepest, static_cast<int>(expr->GetDepth()));
    }
    ForEachChild(expr, level, [&](const Expr child, const int l) {
      FindDeepestColumn(child, l, max_depth, deepest);
    });
  }

  static std::vector<Expr> SelectAndOrderBy(const ManagedPointer<parser::SelectStatement> node) {
    std::vector<Expr> exprs;
    for (const auto &col : node->GetSelectColumns()) exprs.emplace_back(col);
    for (const auto &expr : OrderByWithoutSelectItems(node)) exprs.emplace_back(expr);
    return exprs;
  }

  // ORDER BY 1 points at the select item itself. Walking that twice would double the work for every
  // level of nested subqueries.
  static std::vector<Expr>
  OrderByWithoutSelectItems(const ManagedPointer<parser::SelectStatement> node) {
    std::vector<Expr> out;
    if (node->GetSelectOrderBy() == nullptr) return out;
    const auto &items = node->GetSelectColumns();
    for (const auto &expr : node->GetSelectOrderBy()->GetOrderByExpressions()) {
      const bool is_item = std::any_of(items.begin(), items.end(),
                                       [&](const auto &item) { return item.Get() == expr.Get(); });
      if (!is_item) out.emplace_back(expr);
    }
    return out;
  }

  // Calls fn(child, level) for everything directly inside expr, including CASE and subqueries,
  // which don't keep their parts in GetChildren().
  template <typename F>
  static void ForEachChild(const Expr expr, const int level, const F &fn) {
    for (const auto &child : expr->GetChildren()) {
      if (child != nullptr) fn(child, level);
    }
    if (expr->GetExpressionType() == parser::ExpressionType::OPERATOR_CASE_EXPR) {
      const auto case_expr = expr.CastManagedPointerTo<parser::CaseExpression>();
      for (size_t i = 0; i < case_expr->GetWhenClauseSize(); i++) {
        fn(case_expr->GetWhenClauseCondition(i), level);
        fn(case_expr->GetWhenClauseResult(i), level);
      }
      if (case_expr->GetDefaultClause() != nullptr) fn(case_expr->GetDefaultClause(), level);
    } else if (expr->GetExpressionType() == parser::ExpressionType::ROW_SUBQUERY) {
      ForEachExpression(expr.CastManagedPointerTo<parser::SubqueryExpression>()->GetSubselect(),
                        level + 1, fn);
    }
  }

  template <typename F>
  static void ForEachExpression(const ManagedPointer<parser::SelectStatement> node, const int level,
                                const F &fn) {
    for (const auto &col : node->GetSelectColumns()) fn(col, level);
    if (node->GetSelectTable() != nullptr) ForEachExpression(node->GetSelectTable(), level, fn);
    if (node->GetSelectCondition() != nullptr) fn(node->GetSelectCondition(), level);
    if (const auto group_by = node->GetSelectGroupBy(); group_by != nullptr) {
      for (const auto &key : group_by->GetColumns()) fn(key, level);
      if (group_by->GetHaving() != nullptr) fn(group_by->GetHaving(), level);
    }
    for (const auto &expr : OrderByWithoutSelectItems(node)) fn(expr, level);
    if (const auto limit = node->GetSelectLimit(); limit != nullptr) {
      if (limit->GetLimit() != nullptr) fn(limit->GetLimit(), level);
      if (limit->GetOffset() != nullptr) fn(limit->GetOffset(), level);
    }
  }

  template <typename F>
  static void ForEachExpression(const ManagedPointer<parser::TableRef> table, const int level,
                                const F &fn) {
    if (table->GetSelect() != nullptr) {
      ForEachExpression(table->GetSelect(), level + 1, fn);
    } else if (table->GetJoin() != nullptr) {
      const auto join = table->GetJoin();
      ForEachExpression(join->GetLeftTable(), level, fn);
      ForEachExpression(join->GetRightTable(), level, fn);
      if (join->GetJoinCondition() != nullptr) fn(join->GetJoinCondition(), level);
    } else {
      for (const auto &element : table->GetList()) ForEachExpression(element, level, fn);
    }
  }

  const int depth_;
  std::vector<Expr> keys_;
};

} // namespace db7::binder