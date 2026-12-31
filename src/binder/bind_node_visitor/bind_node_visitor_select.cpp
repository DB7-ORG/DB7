// SELECT and its clauses, except FROM.

#include "binder/bind_node_visitor.hpp"
#include "binder/binder_context.hpp"
#include "binder/binder_scope.hpp"
#include "binder/binder_sherpa.hpp"
#include "binder/clause.hpp"
#include "binder/constant_conversion.hpp"
#include "binder/grouping_checker.hpp"
#include "binder/select_item_lookup.hpp"
#include "binder/type_coercion.hpp"
#include "parser/expressions/constant_value_expression.hpp"
#include "parser/expressions/table_star_expression.hpp"
#include "parser/select_statement.hpp"
#include "parser/table_ref.hpp"

#include <fmt/format.h>
#include <vector>

namespace db7::binder {

void BindNodeVisitor::Visit(ManagedPointer<parser::SelectStatement> node) {
  BINDER_LOG_TRACE("Visiting SelectStatement ...");
  const ContextScope scope(context_); // SELECT is the only place we "descend" in this way

  if (node->GetSelectTable() != nullptr) BindFrom(node);
  if (node->GetSelectCondition() != nullptr) BindClause(node->GetSelectCondition(), kWhere);
  if (node->GetSelectLimit() != nullptr) Bind(node->GetSelectLimit());
  if (node->GetSelectGroupBy() != nullptr) Bind(node->GetSelectGroupBy());
  BindSelectList(node);
  if (node->GetSelectOrderBy() != nullptr) BindOrderBy(node);

  GroupingChecker::Check(node, context_->GetDepth());
  node->SetDepth(context_->GetDepth());
  node->SetOuterColumns(context_->GetOuterColumns());
}

void BindNodeVisitor::BindFrom(ManagedPointer<parser::SelectStatement> node) {
  Bind(node->GetSelectTable());
  // Throws if we have an aggregate belonging to current query for example
  // ERROR: SELECT * FROM users u, LATERAL (SELECT max(u.age)) r
  // FINE: SELECT * FROM users u, LATERAL (SELECT max(u2.age) FROM users u2) r
  if (GroupingChecker::ContainsAggregate(node->GetSelectTable(), context_->GetDepth())) {
    throw BINDER_EXCEPTION("aggregate functions are not allowed in FROM",
                           ErrorCode::ERRCODE_GROUPING_ERROR);
  }
}

void BindNodeVisitor::BindSelectList(ManagedPointer<parser::SelectStatement> node) {
  std::vector<Expr> items; // like the original list, but with every * expanded

  for (const auto &item : node->GetSelectColumns()) {
    if (item->GetExpressionType() == parser::ExpressionType::TABLE_STAR) {
      // If there is a STAR expression but there is no corresponding table specified, Postgres
      // throws a syntax error.
      if (node->GetSelectTable() == nullptr) {
        throw BINDER_EXCEPTION("SELECT * with no tables specified is not valid",
                               ErrorCode::ERRCODE_SYNTAX_ERROR);
      }
      context_->GenerateAllColumnExpressions(
          catalog_, item.CastManagedPointerTo<parser::TableStarExpression>(),
          sherpa_->GetParseResult(), ManagedPointer(&items));
      continue;
    }

    BindClause(item, kSelectList);
    // SELECT NULL and SELECT 'x' are text, like in Postgres. An outer query can already need the
    // type.
    TypeCoercion::ResolveUnknown(item, SqlType(SqlTypeId::Varchar), *sherpa_);
    item->DeriveReturnValueType();
    item->DeriveExpressionName();
    items.push_back(item);
  }
  node->SetSelectColumns(items);
}

void BindNodeVisitor::BindOrderBy(ManagedPointer<parser::SelectStatement> node) {
  const auto &select_exprs = node->GetSelectColumns();
  for (auto &order_expr : node->GetSelectOrderBy()->GetOrderByExpressions()) {
    if (const Expr item = FindSelectItem(order_expr, select_exprs); item != nullptr) {
      order_expr = item; // already bound, and it must not be bound twice
      continue;
    }
    BindClause(order_expr, kOrderBy);

    // DISTINCT leaves only the select select_exprs to sort by.
    if (!node->IsSelectDistinct()) continue;
    const Expr item = FindEqualSelectItem(order_expr, select_exprs);
    if (item == nullptr) {
      throw BINDER_EXCEPTION("for SELECT DISTINCT, ORDER BY expressions must appear in select list",
                             ErrorCode::ERRCODE_INVALID_COLUMN_REFERENCE);
    }
    order_expr = item;
  }
}

void BindNodeVisitor::Visit(ManagedPointer<parser::GroupByDescription> node) {
  BINDER_LOG_TRACE("Visiting GroupByDescription ...");
  for (const auto &key : node->GetColumns()) BindClause(key, kGroupBy);
  if (node->GetHaving() != nullptr) BindClause(node->GetHaving(), kHaving);
}

void BindNodeVisitor::Visit(ManagedPointer<parser::LimitDescription> node) {
  BINDER_LOG_TRACE("Visiting LimitDescription ...");
  if (node->GetLimit() != nullptr) BindRowCount(node->GetLimit(), kLimit);
  if (node->GetOffset() != nullptr) BindRowCount(node->GetOffset(), kOffset);
}

void BindNodeVisitor::BindRowCount(const Expr expr, const Clause &clause) {
  const char *where = clause.no_aggregates; // "LIMIT" or "OFFSET"
  const bool is_constant = expr->GetExpressionType() == parser::ExpressionType::VALUE_CONSTANT;
  {
    const HiddenTablesScope hidden(context_, 0, context_->GetTableCount());
    BindClause(expr, clause);
  }
  TypeCoercion::ResolveUnknown(expr, SqlType(SqlTypeId::BigInt), *sherpa_); // LIMIT '2'
  if (is_constant) {
    ConstantConversion::Convert(expr.CastManagedPointerTo<parser::ConstantValueExpression>(),
                                SqlType(SqlTypeId::BigInt));
  }

  if (!IsIntegral(expr->GetReturnValueType().id)) {
    throw BINDER_EXCEPTION(fmt::format("argument of {} must be an integer, not {}", where,
                                       SqlTypeName(expr->GetReturnValueType())),
                           ErrorCode::ERRCODE_DATATYPE_MISMATCH);
  }
  if (is_constant) {
    const auto constant = expr.CastManagedPointerTo<parser::ConstantValueExpression>();
    if (!constant->IsNull() && constant->GetInteger().val_ < 0) {
      throw BINDER_EXCEPTION(fmt::format("{} must not be negative", where),
                             ErrorCode::ERRCODE_INVALID_ROW_COUNT_IN_LIMIT_CLAUSE);
    }
  }
}

} // namespace db7::binder
