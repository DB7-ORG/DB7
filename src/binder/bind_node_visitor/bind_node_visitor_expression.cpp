// Expressions. Every Visit binds the children first, and then checks and converts their types.

#include "binder/bind_node_visitor.hpp"
#include "binder/binder_context.hpp"
#include "binder/binder_sherpa.hpp"
#include "binder/constant_conversion.hpp"
#include "binder/type_coercion.hpp"
#include "catalog/catalog_accessor.hpp"
#include "parser/expressions/aggregate_expression.hpp"
#include "parser/expressions/case_expression.hpp"
#include "parser/expressions/column_value_expression.hpp"
#include "parser/expressions/comparison_expression.hpp"
#include "parser/expressions/conjunction_expression.hpp"
#include "parser/expressions/function_expression.hpp"
#include "parser/expressions/operator_expression.hpp"
#include "parser/expressions/parameter_value_expression.hpp"
#include "parser/expressions/subquery_expression.hpp"
#include "parser/expressions/table_star_expression.hpp"
#include "parser/expressions/type_cast_expression.hpp"
#include "parser/select_statement.hpp"

#include <fmt/format.h>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace db7::binder {

using parser::ExpressionType;

std::optional<SqlType> BindNodeVisitor::UnifyChildren(const Expr expr) {
  const auto type = TypeCoercion::CommonType(expr->GetChildren());
  if (!type.has_value()) return std::nullopt;
  for (auto &child : expr->children_) {
    if (auto cast = TypeCoercion::Coerce(ManagedPointer(child), *type, *sherpa_)) {
      child = std::move(cast);
    }
  }
  return type;
}

// -------------------------------------------------------------------------
// Columns, parameters and subqueries
// -------------------------------------------------------------------------

void BindNodeVisitor::Visit(ManagedPointer<parser::ColumnValueExpression> expr) {
  BINDER_LOG_TRACE("Visiting ColumnValueExpression ...");
  // TODO(Ling): consider remove precondition check if the *_oid_ will never be initialized till
  // binder
  //  That is, the object would not be initialized using ColumnValueExpression(database_oid,
  //  table_oid, column_oid) at this point
  if (expr->GetTableOid() != catalog::INVALID_TABLE_OID ||
      expr->GetColumnOid() != catalog::INVALID_COLUMN_OID) {
    return;
  }

  if (!expr->GetTableAlias().Empty()) {
    BindQualifiedColumn(expr);
  } else if (context_ == nullptr || !context_->SetColumnPosTuple(catalog_, expr)) {
    throw BINDER_EXCEPTION(
        fmt::format("column \"{}\" does not exist", expr->GetColumnName().GetIdentifierName()),
        ErrorCode::ERRCODE_UNDEFINED_COLUMN);
  }
  context_->CheckNotHidden(expr);
  context_->AddOuterColumn(expr);
}

void BindNodeVisitor::BindQualifiedColumn(ManagedPointer<parser::ColumnValueExpression> expr) {
  // A copy on purpose: SetTableAlias below replaces the expression's alias, and the checks further
  // down want the alias as it was written.
  const parser::AliasType table_alias = expr->GetTableAlias();
  const Identifier &table_name = table_alias.GetName();
  // Identifier compares case-insensitively, so the names need no lower-casing here.
  const Identifier &col_name = expr->GetColumnName();

  // A qualified column (t.a) with no FROM clause at all, e.g. SELECT t.a;
  if (context_ == nullptr) {
    throw BINDER_EXCEPTION(
        fmt::format("missing FROM-clause entry for table \"{}\"", table_name.GetIdentifierName()),
        ErrorCode::ERRCODE_UNDEFINED_TABLE);
  }

  // We need to update the table alias serial number to match that of the corresponding tableref if
  // there is one
  expr->SetTableAlias(context_->FindTableAlias(table_name));

  ManagedPointer<catalog::TableCatalogEntryBase> table;
  if (context_->GetRegularTableObj(table_name, expr, table)) {
    if (!BinderContext::ColumnInSchema(table, col_name)) {
      throw BINDER_EXCEPTION(
          fmt::format("column \"{}\" does not exist", col_name.GetIdentifierName()),
          ErrorCode::ERRCODE_UNDEFINED_COLUMN);
    }
    BinderContext::SetColumnPosTuple(catalog_, col_name, table, expr);
  } else if (!context_->CheckNestedTableColumn(table_alias, col_name, expr)) {
    throw BINDER_EXCEPTION(fmt::format("Invalid table reference {}",
                                       expr->GetTableAlias().GetName().GetIdentifierName()),
                           ErrorCode::ERRCODE_UNDEFINED_TABLE);
  }
}

void BindNodeVisitor::Visit(ManagedPointer<parser::ParameterValueExpression> expr) {
  BINDER_LOG_TRACE("Visiting ParameterValueExpression ...");
  sherpa_->BindParameter(expr);
}

void BindNodeVisitor::Visit(ManagedPointer<parser::TableStarExpression> expr) {
  BINDER_LOG_TRACE("Visiting TableStarExpression ...");
  (void)expr; // BindSelectList handles the ones that are allowed
  throw BINDER_EXCEPTION("* is only supported directly in a SELECT list",
                         ErrorCode::ERRCODE_FEATURE_NOT_SUPPORTED);
}

void BindNodeVisitor::Visit(ManagedPointer<parser::SubqueryExpression> expr) {
  BINDER_LOG_TRACE("Visiting SubqueryExpression ...");
  Bind(expr->GetSubselect());

  if (expr->GetKind() != parser::SubqueryKind::Scalar) return;
  if (expr->GetSubselect()->GetSelectColumns().size() != 1) {
    throw BINDER_EXCEPTION("subquery must return only one column", ErrorCode::ERRCODE_SYNTAX_ERROR);
  }
  expr->DeriveReturnValueType();
}

// -------------------------------------------------------------------------
// Conditions
// -------------------------------------------------------------------------

void BindNodeVisitor::Visit(ManagedPointer<parser::ConjunctionExpression> expr) {
  BINDER_LOG_TRACE("Visiting ConjunctionExpression ...");
  BindChildren(expr);
  const char *op = expr->GetExpressionType() == ExpressionType::CONJUNCTION_AND ? "AND" : "OR";
  for (const auto child : expr->GetChildren()) TypeCoercion::CoerceToBoolean(child, op, *sherpa_);
}

void BindNodeVisitor::Visit(ManagedPointer<parser::ComparisonExpression> expr) {
  BINDER_LOG_TRACE("Visiting ComparisonExpression ...");
  BindChildren(expr);

  const auto op = expr->GetExpressionType();
  const auto rhs = expr->GetChild(1);
  if (op == ExpressionType::COMPARE_IN &&
      rhs->GetExpressionType() == ExpressionType::ROW_SUBQUERY &&
      rhs.CastManagedPointerTo<parser::SubqueryExpression>()->GetKind() ==
          parser::SubqueryKind::In) {
    TypeCoercion::CheckInSubqueryTypes(expr);
    if (expr->GetChild(0)->GetExpressionType() == ExpressionType::OPERATOR_ROW) return;
  }

  const auto type = UnifyChildren(expr.CastManagedPointerTo<parser::AbstractExpression>());
  if ((op == ExpressionType::COMPARE_LIKE || op == ExpressionType::COMPARE_NOT_LIKE) &&
      type.has_value() && type->id != SqlTypeId::Varchar) {
    throw BINDER_EXCEPTION("LIKE needs text operands", ErrorCode::ERRCODE_DATATYPE_MISMATCH);
  }

  // A cast of a constant was already done at bind time, so replace it with the constant. This comes
  // after UnifyChildren, which must still see that '18'::text is text and not a quoted number.
  for (size_t i = 0; i < expr->GetChildrenSize(); ++i) {
    const auto child = expr->GetChild(i);
    if (child->GetExpressionType() == ExpressionType::OPERATOR_CAST &&
        child->GetChild(0)->GetExpressionType() == ExpressionType::VALUE_CONSTANT) {
      expr->SetChild(i, child->GetChild(0));
    }
  }
}

// -------------------------------------------------------------------------
// Values
// -------------------------------------------------------------------------

void BindNodeVisitor::Visit(ManagedPointer<parser::OperatorExpression> expr) {
  BINDER_LOG_TRACE("Visiting OperatorExpression ...");
  BindChildren(expr);
  const Expr base = expr.CastManagedPointerTo<parser::AbstractExpression>();

  switch (expr->GetExpressionType()) {
  case ExpressionType::OPERATOR_ROW: return; // each field keeps its own type
  case ExpressionType::OPERATOR_NOT:
    TypeCoercion::CoerceToBoolean(expr->GetChild(0), "NOT", *sherpa_);
    break;
  case ExpressionType::OPERATOR_IS_NULL:
  case ExpressionType::OPERATOR_IS_NOT_NULL:
  case ExpressionType::OPERATOR_EXISTS: break; // work on any type
  case ExpressionType::OPERATOR_NULL_IF:
  case ExpressionType::OPERATOR_COALESCE: // any type, but the same one
    if (!UnifyChildren(base).has_value()) TypeCoercion::NullsToText(expr->GetChildren());
    break;
  case ExpressionType::OPERATOR_CONCAT: {
    const auto type = UnifyChildren(base);
    if (!type.has_value()) {
      TypeCoercion::NullsToText(expr->GetChildren());
    } else if (type->id != SqlTypeId::Varchar) {
      throw BINDER_EXCEPTION("|| needs text operands", ErrorCode::ERRCODE_DATATYPE_MISMATCH);
    }
    break;
  }
  default: { // + - * / % and unary minus
    const auto type = UnifyChildren(base);
    if (!type.has_value() || !IsNumeric(type->id)) {
      throw BINDER_EXCEPTION("arithmetic needs numeric operands",
                             ErrorCode::ERRCODE_DATATYPE_MISMATCH);
    }
    break;
  }
  }

  expr->DeriveReturnValueType();
}

void BindNodeVisitor::Visit(ManagedPointer<parser::CaseExpression> expr) {
  BINDER_LOG_TRACE("Visiting CaseExpression ...");
  std::vector<Expr> results; // every THEN, then ELSE
  const size_t when_count = expr->GetWhenClauseSize();
  for (size_t i = 0; i < when_count; ++i) {
    Bind(expr->GetWhenClauseCondition(i));
    TypeCoercion::CoerceToBoolean(expr->GetWhenClauseCondition(i), "CASE/WHEN", *sherpa_);
    Bind(expr->GetWhenClauseResult(i));
    results.push_back(expr->GetWhenClauseResult(i));
  }
  if (expr->GetDefaultClause() != nullptr) {
    Bind(expr->GetDefaultClause());
    results.push_back(expr->GetDefaultClause());
  }

  const auto type = TypeCoercion::CommonType(results);
  if (!type.has_value()) {
    TypeCoercion::NullsToText(results);
    expr->SetReturnValueType(SqlType(SqlTypeId::Varchar));
    return;
  }
  for (size_t i = 0; i < results.size(); ++i) {
    auto cast = TypeCoercion::Coerce(results[i], *type, *sherpa_);
    if (cast == nullptr) continue;
    if (i < when_count) {
      expr->SetWhenClauseResult(i, std::move(cast));
    } else {
      expr->SetDefaultClause(std::move(cast));
    }
  }
  expr->SetReturnValueType(*type);
}

void BindNodeVisitor::Visit(ManagedPointer<parser::TypeCastExpression> expr) {
  BINDER_LOG_TRACE("Visiting TypeCastExpression...");
  DB7_ASSERT(1 == expr->GetChildrenSize(), "TypeCastExpression should have exactly 1 child.");
  const auto child = expr->GetChild(0);

  // Values known at bind time are converted in place; anything else stays a runtime cast.
  if (child->GetExpressionType() == ExpressionType::VALUE_CONSTANT) {
    ConstantConversion::Convert(child.CastManagedPointerTo<parser::ConstantValueExpression>(),
                                expr->GetReturnValueType());
    return;
  }
  if (child->GetExpressionType() == ExpressionType::VALUE_PARAMETER) {
    const auto parameter = child.CastManagedPointerTo<parser::ParameterValueExpression>();
    if (!sherpa_->IsParameterTypeFixed(parameter)) {
      sherpa_->ConvertParameter(parameter, expr->GetReturnValueType());
      return;
    }
  }
  BindChildren(expr);
}

void BindNodeVisitor::Visit(ManagedPointer<parser::AggregateExpression> expr) {
  BINDER_LOG_TRACE("Visiting AggregateExpression ...");
  BindChildren(expr);

  const auto arg = expr->GetChild(0);
  const SqlTypeId type = arg->GetReturnValueType().id;

  if (arg->GetExpressionType() == ExpressionType::STAR &&
      expr->GetExpressionType() != ExpressionType::AGGREGATE_COUNT) {
    throw BINDER_EXCEPTION("only count can be used with *", ErrorCode::ERRCODE_UNDEFINED_FUNCTION);
  }

  switch (expr->GetExpressionType()) {
  case ExpressionType::AGGREGATE_SUM:
  case ExpressionType::AGGREGATE_AVG:
    if (!IsNumeric(type)) {
      throw BINDER_EXCEPTION("sum and avg need a numeric argument",
                             ErrorCode::ERRCODE_DATATYPE_MISMATCH);
    }
    break;
  case ExpressionType::AGGREGATE_MIN:
  case ExpressionType::AGGREGATE_MAX:
    if (type == SqlTypeId::Boolean) {
      throw BINDER_EXCEPTION("min and max don't work on booleans",
                             ErrorCode::ERRCODE_DATATYPE_MISMATCH);
    }
    if (type == SqlTypeId::Invalid) TypeCoercion::NullsToText(expr->GetChildren());
    break;
  default: break; // count takes anything
  }
  expr->DeriveReturnValueType();
}

void BindNodeVisitor::Visit(ManagedPointer<parser::FunctionExpression> expr) {
  BINDER_LOG_TRACE("Visiting FunctionExpression ...");
  BindChildren(expr);

  // TODO: resolve against a table of built-in functions (name + argument SqlTypes -> function id
  // and return type). Until then, fail here: letting the call through would leave the expression
  // with an Invalid return type and break later stages in confusing ways.
  throw BINDER_EXCEPTION(fmt::format("function {}() does not exist", expr->GetFullName()),
                         ErrorCode::ERRCODE_UNDEFINED_FUNCTION);
}

} // namespace db7::binder
