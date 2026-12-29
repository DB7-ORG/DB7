#include "binder/bind_node_visitor.hpp"
#include "binder/binder_context.hpp"
#include "binder/binder_sherpa.hpp"
#include "binder/binder_util.hpp"
#include "binder/grouping_checker.hpp"
#include "catalog/catalog_accessor.hpp"
#include "parser/expression_util.hpp"
#include "parser/expressions/aggregate_expression.hpp"
#include "parser/expressions/case_expression.hpp"
#include "parser/expressions/column_value_expression.hpp"
#include "parser/expressions/comparison_expression.hpp"
#include "parser/expressions/conjunction_expression.hpp"
#include "parser/expressions/constant_value_expression.hpp"
#include "parser/expressions/default_value_expression.hpp"
#include "parser/expressions/derived_value_expression.hpp"
#include "parser/expressions/function_expression.hpp"
#include "parser/expressions/operator_expression.hpp"
#include "parser/expressions/parameter_value_expression.hpp"
#include "parser/expressions/subquery_expression.hpp"
#include "parser/expressions/table_star_expression.hpp"
#include "parser/expressions/type_cast_expression.hpp"
#include "parser/select_statement.hpp"
#include "parser/table_ref.hpp"

#include <algorithm>
#include <fmt/format.h> // adjust to your vendored fmt path
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace db7::binder {
namespace {

// For operands that are all NULL: the result is text, like SELECT NULL.
void NullsToText(const std::vector<ManagedPointer<parser::AbstractExpression>> &operands) {
  for (const auto &operand : operands) {
    if (operand->GetExpressionType() != parser::ExpressionType::VALUE_CONSTANT) continue;
    BinderUtil::CheckAndTryPromoteType(
        operand.CastManagedPointerTo<parser::ConstantValueExpression>(),
        SqlType(SqlTypeId::Varchar));
  }
}

} // namespace

BindNodeVisitor::BindNodeVisitor(const ManagedPointer<catalog::CatalogAccessor> catalog)
    : catalog_(catalog), sherpa_(nullptr) {}

BindNodeVisitor::~BindNodeVisitor() = default;

void BindNodeVisitor::BindNameToNode(
    ManagedPointer<parser::ParseResult> parse_result,
    const ManagedPointer<std::vector<parser::ConstantValueExpression>> parameters,
    const ManagedPointer<std::vector<SqlType>> desired_parameter_types) {
  DB7_ASSERT(parse_result != nullptr,
             "We shouldn't be trying to bind something without a ParseResult.");
  sherpa_ = std::make_unique<BinderSherpa>(parse_result, parameters, desired_parameter_types);
  DB7_ASSERT(sherpa_->GetParseResult()->GetStatements().size() == 1,
             "Binder can only bind one at a time.");
  sherpa_->GetParseResult()->GetStatement(0)->Accept(
      ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
}

// Every condition (WHERE, ON, HAVING, AND, OR, NOT, CASE WHEN) goes through here once it's bound.
void BindNodeVisitor::CoerceToBoolean(ManagedPointer<parser::AbstractExpression> expr,
                                      const char *where) {
  if (expr->GetReturnValueType().GetTypeId() == SqlTypeId::Invalid &&
      expr->GetExpressionType() == parser::ExpressionType::VALUE_CONSTANT) { // untyped NULL
    BinderUtil::CheckAndTryPromoteType(expr.CastManagedPointerTo<parser::ConstantValueExpression>(),
                                       SqlType(SqlTypeId::Boolean));
  }
  if (expr->GetReturnValueType().GetTypeId() != SqlTypeId::Boolean) {
    throw BINDER_EXCEPTION(fmt::format("argument of {} must be type boolean", where),
                           ErrorCode::ERRCODE_DATATYPE_MISMATCH);
  }
}

void BindNodeVisitor::Visit(ManagedPointer<parser::SelectStatement> node) {
  BINDER_LOG_TRACE("Visiting SelectStatement ...");
  SqlNodeVisitor::Visit(node);

  // Construct a new BinderContext from the current context;
  // SELECT is the only place we "descend" in this way
  BinderContext context(context_);
  context_ = ManagedPointer(&context);

  // FROM
  if (node->GetSelectTable() != nullptr) {
    node->GetSelectTable()->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
    if (GroupingChecker::ContainsAggregate(node->GetSelectTable(), context_->GetDepth())) {
      throw BINDER_EXCEPTION("aggregate functions are not allowed in FROM",
                             ErrorCode::ERRCODE_GROUPING_ERROR);
    }
  }

  // WHERE
  if (node->GetSelectCondition() != nullptr) {
    node->GetSelectCondition()->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
    CoerceToBoolean(node->GetSelectCondition(), "WHERE");
    if (GroupingChecker::ContainsAggregate(node->GetSelectCondition(), context_->GetDepth())) {
      throw BINDER_EXCEPTION("aggregate functions are not allowed in WHERE",
                             ErrorCode::ERRCODE_GROUPING_ERROR);
    }
    node->GetSelectCondition()->DeriveDepth();
    node->GetSelectCondition()->DeriveSubqueryFlag();
  }

  // LIMIT
  if (node->GetSelectLimit() != nullptr) {
    node->GetSelectLimit()->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
  }

  // GROUP BY
  if (node->GetSelectGroupBy() != nullptr) {
    node->GetSelectGroupBy()->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
  }

  std::vector<ManagedPointer<parser::AbstractExpression>> new_select_list{};

  BINDER_LOG_TRACE("Gathering select columns...");
  for (auto &select_element : node->GetSelectColumns()) {
    // If NULL was provided as a select column, in postgres the default type is "text". See #1020.
    if (select_element->GetExpressionType() == parser::ExpressionType::VALUE_CONSTANT) {
      auto cve = select_element.CastManagedPointerTo<parser::ConstantValueExpression>();
      // Compare only the type id: SqlType(SqlTypeId::Invalid) may differ from the parser's NULL
      // type in other fields (nullable), and then == would never be true.
      if (cve->IsNull() &&
          sherpa_->GetDesiredType(select_element).GetTypeId() == SqlTypeId::Invalid) {
        sherpa_->SetDesiredType(select_element, SqlType(SqlTypeId::Varchar));
      }
    }

    if (select_element->GetExpressionType() == parser::ExpressionType::TABLE_STAR) {
      // If there is a STAR expression but there is no corresponding table specified, Postgres
      // throws a syntax error.
      if (node->GetSelectTable() == nullptr) {
        throw BINDER_EXCEPTION("SELECT * with no tables specified is not valid",
                               ErrorCode::ERRCODE_SYNTAX_ERROR);
      }
      context_->GenerateAllColumnExpressions(
          catalog_, select_element.CastManagedPointerTo<parser::TableStarExpression>(),
          sherpa_->GetParseResult(), ManagedPointer(&new_select_list));
      continue;
    }

    select_element->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());

    // Derive depth for all exprs in the select clause
    select_element->DeriveDepth();

    select_element->DeriveSubqueryFlag();

    // Traverse the expression to deduce expression value type and name
    select_element->DeriveReturnValueType();
    select_element->DeriveExpressionName();

    new_select_list.push_back(select_element);
  }

  node->SetSelectColumns(new_select_list);

  node->SetDepth(context_->GetDepth());

  if (node->GetSelectOrderBy() != nullptr) BindOrderBy(node);

  GroupingChecker::Check(node, context_->GetDepth());

  node->SetOuterColumns(context_->GetOuterColumns());

  context_ = context_->GetUpperContext();
}

void BindNodeVisitor::BindOrderBy(ManagedPointer<parser::SelectStatement> node) {
  const auto &items = node->GetSelectColumns();
  UnifyOrderByExpression(node->GetSelectOrderBy(), items);

  for (auto &expr : node->GetSelectOrderBy()->GetOrderByExpressions()) {
    // ORDER BY 1 now points at the select item itself, which must not be bound twice.
    if (std::any_of(items.begin(), items.end(),
                    [&](const auto &item) { return item.Get() == expr.Get(); })) {
      continue;
    }
    expr->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
    expr->DeriveDepth();
    expr->DeriveSubqueryFlag();

    // DISTINCT leaves only the select items to sort by.
    if (!node->IsSelectDistinct()) continue;
    const auto item = std::find_if(items.begin(), items.end(), [&](const auto &item) {
      return item->EqualsIgnoringAlias(*expr);
    });
    if (item == items.end()) {
      throw BINDER_EXCEPTION("for SELECT DISTINCT, ORDER BY expressions must appear in select list",
                             ErrorCode::ERRCODE_INVALID_COLUMN_REFERENCE);
    }
    expr = *item;
  }
}

void BindNodeVisitor::Visit(ManagedPointer<parser::VariableSetStatement> node) {
  BINDER_LOG_TRACE("Visiting VariableSetStatement ...");
  SqlNodeVisitor::Visit(node);
}

void BindNodeVisitor::Visit(ManagedPointer<parser::AggregateExpression> expr) {
  BINDER_LOG_TRACE("Visiting AggregateExpression ...");
  SqlNodeVisitor::Visit(expr);

  const auto arg = expr->GetChild(0);
  const SqlTypeId type = expr->GetChild(0)->GetReturnValueType().id;

  if (arg->GetExpressionType() == parser::ExpressionType::STAR &&
      expr->GetExpressionType() != parser::ExpressionType::AGGREGATE_COUNT) {
    throw BINDER_EXCEPTION("only count can be used with *", ErrorCode::ERRCODE_UNDEFINED_FUNCTION);
  }

  switch (expr->GetExpressionType()) {
  case parser::ExpressionType::AGGREGATE_SUM:
  case parser::ExpressionType::AGGREGATE_AVG:
    if (!IsNumeric(type)) {
      throw BINDER_EXCEPTION("sum and avg need a numeric argument",
                             ErrorCode::ERRCODE_DATATYPE_MISMATCH);
    }
    break;
  case parser::ExpressionType::AGGREGATE_MIN:
  case parser::ExpressionType::AGGREGATE_MAX:
    if (type == SqlTypeId::Boolean) {
      throw BINDER_EXCEPTION("min and max don't work on booleans",
                             ErrorCode::ERRCODE_DATATYPE_MISMATCH);
    }
    if (type == SqlTypeId::Invalid) NullsToText(expr->GetChildren());
    break;
  default: break; // count takes anything
  }
  expr->DeriveReturnValueType();
}

void BindNodeVisitor::Visit(ManagedPointer<parser::CaseExpression> expr) {
  BINDER_LOG_TRACE("Visiting CaseExpression ...");
  SqlNodeVisitor::Visit(expr);
  const auto visitor = ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>();

  std::vector<ManagedPointer<parser::AbstractExpression>> results; // every THEN, then ELSE
  const size_t when_count = expr->GetWhenClauseSize();
  for (size_t i = 0; i < when_count; ++i) {
    expr->GetWhenClauseCondition(i)->Accept(visitor);
    CoerceToBoolean(expr->GetWhenClauseCondition(i), "CASE/WHEN");
    expr->GetWhenClauseResult(i)->Accept(visitor);
    results.push_back(expr->GetWhenClauseResult(i));
  }
  if (expr->GetDefaultClause() != nullptr) {
    expr->GetDefaultClause()->Accept(visitor);
    results.push_back(expr->GetDefaultClause());
  }

  const auto type =
      UnifyTypes(results, [&](size_t i, std::unique_ptr<parser::AbstractExpression> cast) {
        if (i < when_count) {
          expr->SetWhenClauseResult(i, std::move(cast));
        } else {
          expr->SetDefaultClause(std::move(cast));
        }
      });
  if (!type.has_value()) NullsToText(results);
  expr->SetReturnValueType(type.value_or(SqlType(SqlTypeId::Varchar)));
}

void BindNodeVisitor::Visit(ManagedPointer<parser::ColumnValueExpression> expr) {
  BINDER_LOG_TRACE("Visiting ColumnValueExpression ...");
  SqlNodeVisitor::Visit(expr);

  // TODO(Ling): consider remove precondition check if the *_oid_ will never be initialized till
  // binder
  //  That is, the object would not be initialized using ColumnValueExpression(database_oid,
  //  table_oid, column_oid) at this point
  if (expr->GetTableOid() == catalog::INVALID_TABLE_OID &&
      expr->GetColumnOid() == catalog::INVALID_COLUMN_OID) {
    ManagedPointer<catalog::TableCatalogEntryBase> tuple;
    // A copy on purpose: SetTableAlias below replaces the expression's alias, and the checks
    // further down want the alias as it was written.
    const auto table_alias = expr->GetTableAlias();
    const Identifier &table_alias_name = table_alias.GetName();
    // Identifier compares case-insensitively, so the names need no lower-casing here.
    const Identifier &col_name = expr->GetColumnName();

    // Table name not specified in the expression. Loop through all the table in the binder context.
    if (table_alias.Empty()) {
      if (context_ == nullptr || !context_->SetColumnPosTuple(catalog_, expr)) {
        throw BINDER_EXCEPTION(
            fmt::format("column \"{}\" does not exist", col_name.GetIdentifierName()),
            ErrorCode::ERRCODE_UNDEFINED_COLUMN);
      }
    } else {
      // Table name is present

      // A qualified column (t.a) with no FROM clause at all, e.g. SELECT t.a;
      if (context_ == nullptr) {
        throw BINDER_EXCEPTION(fmt::format("missing FROM-clause entry for table \"{}\"",
                                           table_alias_name.GetIdentifierName()),
                               ErrorCode::ERRCODE_UNDEFINED_TABLE);
      }

      // We need to update the table alias serial number to match that of the corresponding tableref
      // if there is one
      expr->SetTableAlias(context_->FindTableAlias(table_alias_name));
      if (context_->GetRegularTableObj(table_alias_name, expr, tuple)) {
        if (!BinderContext::ColumnInSchema(tuple, col_name)) {
          throw BINDER_EXCEPTION(
              fmt::format("column \"{}\" does not exist", col_name.GetIdentifierName()),
              ErrorCode::ERRCODE_UNDEFINED_COLUMN);
        }
        BinderContext::SetColumnPosTuple(catalog_, col_name, tuple, expr);
      } else if (!context_->CheckNestedTableColumn(table_alias, col_name, expr)) {
        throw BINDER_EXCEPTION(fmt::format("Invalid table reference {}",
                                           expr->GetTableAlias().GetName().GetIdentifierName()),
                               ErrorCode::ERRCODE_UNDEFINED_TABLE);
      }
    }
    context_->CheckNotHidden(expr);
    context_->AddOuterColumn(expr);
  }
}

bool BindNodeVisitor::NeedsConversion(const SqlType &from, const SqlType &to) {
  if (from.id != to.id) return true;
  return to.id == SqlTypeId::Decimal && (from.precision != to.precision || from.scale != to.scale);
}

// Gives all operands one type, or throws if there is none that fits. Constants are converted here;
// anything else is handed to replace() wrapped in a cast. Returns the type, or nullopt if every
// operand is NULL.
std::optional<SqlType>
BindNodeVisitor::UnifyTypes(const std::vector<ManagedPointer<parser::AbstractExpression>> &operands,
                            const ReplaceOperand &replace) {
  const auto skip = [](ManagedPointer<parser::AbstractExpression> c) {
    return c->GetExpressionType() == parser::ExpressionType::ROW_SUBQUERY;
  };
  // '18' and a text parameter have no fixed type yet: they take the type of the other operands.
  const auto is_quoted = [](ManagedPointer<parser::AbstractExpression> c) {
    return c->GetReturnValueType().id == SqlTypeId::Varchar &&
           (c->GetExpressionType() == parser::ExpressionType::VALUE_CONSTANT ||
            c->GetExpressionType() == parser::ExpressionType::VALUE_PARAMETER);
  };

  // 1. Fold the operand types into one target type. NULLs, IN subqueries (both Invalid) and quoted
  // constants don't take part.
  std::optional<SqlType> target;
  bool has_quoted = false;
  for (size_t i = 0; i < operands.size(); ++i) {
    const auto child = operands[i];
    const SqlType t = child->GetReturnValueType();
    if (t.id == SqlTypeId::Invalid) continue;
    if (is_quoted(child)) {
      has_quoted = true;
      continue;
    }
    if (!target.has_value()) {
      target = t;
      continue;
    }
    const auto next = BinderUtil::CommonComparisonType(*target, t);
    if (!next.has_value()) {
      throw BINDER_EXCEPTION(
          fmt::format("cannot combine {} with {}", SqlTypeName(*target), SqlTypeName(t)),
          ErrorCode::ERRCODE_DATATYPE_MISMATCH);
    }
    target = next;
  }
  if (!target.has_value()) {
    if (!has_quoted) return std::nullopt; // all NULL
    target = SqlType(SqlTypeId::Varchar);
  }

  // 2. Convert every operand that isn't already the target type. Subqueries are left alone: a cast
  // would copy the whole subquery.
  for (size_t i = 0; i < operands.size(); ++i) {
    const auto child = operands[i];
    if (skip(child)) continue;
    const SqlType ct = child->GetReturnValueType();
    const bool is_null = ct.id == SqlTypeId::Invalid;
    if (!is_null && !NeedsConversion(ct, *target)) continue;

    if (child->GetExpressionType() == parser::ExpressionType::VALUE_CONSTANT) {
      BinderUtil::CheckAndTryPromoteType(
          child.CastManagedPointerTo<parser::ConstantValueExpression>(), *target);
      continue;
    }
    if (is_quoted(child) ||
        (is_null && child->GetExpressionType() == parser::ExpressionType::VALUE_PARAMETER)) {
      // Visiting a parameter converts its value to the desired type.
      sherpa_->SetDesiredType(child, *target);
      child->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
      continue;
    }
    if (is_null) continue; // no type known: nothing to convert from

    std::vector<std::unique_ptr<parser::AbstractExpression>> cast_children;
    cast_children.emplace_back(child->Copy());
    replace(i, std::make_unique<parser::TypeCastExpression>(*target, std::move(cast_children)));
  }
  return target;
}

std::optional<SqlType>
BindNodeVisitor::UnifyOperands(ManagedPointer<parser::AbstractExpression> expr, size_t first,
                               size_t last) {
  std::vector<ManagedPointer<parser::AbstractExpression>> operands;
  for (size_t i = first; i < last; ++i) operands.push_back(expr->GetChild(i));
  return UnifyTypes(operands, [&](size_t i, std::unique_ptr<parser::AbstractExpression> cast) {
    expr->SetChild(first + i, ManagedPointer<parser::AbstractExpression>(cast.get()));
  });
}

void BindNodeVisitor::CheckInSubquery(ManagedPointer<parser::ComparisonExpression> expr) {
  const auto lhs = expr->GetChild(0);
  const auto select =
      expr->GetChild(1).CastManagedPointerTo<parser::SubqueryExpression>()->GetSubselect();
  const auto &columns = select->GetSelectColumns();

  const bool is_row = lhs->GetExpressionType() == parser::ExpressionType::OPERATOR_ROW;
  const size_t left = is_row ? lhs->GetChildrenSize() : 1;
  if (left != columns.size()) {
    throw BINDER_EXCEPTION(columns.size() > left ? "subquery has too many columns"
                                                 : "subquery has too few columns",
                           ErrorCode::ERRCODE_SYNTAX_ERROR);
  }

  for (size_t i = 0; i < left; i++) {
    const SqlType l = (is_row ? lhs->GetChild(i) : lhs)->GetReturnValueType();
    const SqlType r = columns[i]->GetReturnValueType();
    if (l.id == SqlTypeId::Invalid || r.id == SqlTypeId::Invalid) continue; // untyped NULL
    if (!BinderUtil::CommonComparisonType(l, r).has_value()) {
      throw BINDER_EXCEPTION(
          fmt::format("cannot compare {} with {}", SqlTypeName(l), SqlTypeName(r)),
          ErrorCode::ERRCODE_DATATYPE_MISMATCH);
    }
  }
}

void BindNodeVisitor::Visit(ManagedPointer<parser::ComparisonExpression> expr) {
  BINDER_LOG_TRACE("Visiting ComparisonExpression ...");
  SqlNodeVisitor::Visit(expr);

  const auto rhs = expr->GetChild(1);
  if (expr->GetExpressionType() == parser::ExpressionType::COMPARE_IN &&
      rhs->GetExpressionType() == parser::ExpressionType::ROW_SUBQUERY &&
      rhs.CastManagedPointerTo<parser::SubqueryExpression>()->GetKind() ==
          parser::SubqueryKind::In) {
    CheckInSubquery(expr);
    if (expr->GetChild(0)->GetExpressionType() == parser::ExpressionType::OPERATOR_ROW) return;
  }

  const auto type = UnifyOperands(expr.CastManagedPointerTo<parser::AbstractExpression>(), 0,
                                  expr->GetChildrenSize());
  if ((expr->GetExpressionType() == parser::ExpressionType::COMPARE_LIKE ||
       expr->GetExpressionType() == parser::ExpressionType::COMPARE_NOT_LIKE) &&
      type.has_value() && type->id != SqlTypeId::Varchar) {
    throw BINDER_EXCEPTION("LIKE needs text operands", ErrorCode::ERRCODE_DATATYPE_MISMATCH);
  }

  // A cast of a constant was already done at bind time, so replace it with the constant. This comes
  // after UnifyOperands, which must still see that '18'::text is text and not a quoted number.
  for (size_t i = 0; i < expr->GetChildrenSize(); ++i) {
    auto child = expr->GetChild(i);
    if (child->GetExpressionType() == parser::ExpressionType::OPERATOR_CAST &&
        child->GetChild(0)->GetExpressionType() == parser::ExpressionType::VALUE_CONSTANT) {
      expr->SetChild(i, child->GetChild(0));
    }
  }
}

void BindNodeVisitor::Visit(ManagedPointer<parser::ConjunctionExpression> expr) {
  BINDER_LOG_TRACE("Visiting ConjunctionExpression ...");
  SqlNodeVisitor::Visit(expr);
  const char *op =
      expr->GetExpressionType() == parser::ExpressionType::CONJUNCTION_AND ? "AND" : "OR";
  for (const auto child : expr->GetChildren()) CoerceToBoolean(child, op);
}

void BindNodeVisitor::Visit(ManagedPointer<parser::ConstantValueExpression> expr) {
  BINDER_LOG_TRACE("Visiting ConstantValueExpression ...");
  SqlNodeVisitor::Visit(expr);

  const auto desired_type =
      sherpa_->GetDesiredType(expr.CastManagedPointerTo<parser::AbstractExpression>());
  BinderUtil::CheckAndTryPromoteType(expr, desired_type);
  expr->DeriveReturnValueType();
}

void BindNodeVisitor::Visit(ManagedPointer<parser::DefaultValueExpression> expr) {
  BINDER_LOG_TRACE("Visiting DefaultValueExpression ...");
  SqlNodeVisitor::Visit(expr);
}

void BindNodeVisitor::Visit(ManagedPointer<parser::DerivedValueExpression> expr) {
  BINDER_LOG_TRACE("Visiting DerivedValueExpression ...");
  SqlNodeVisitor::Visit(expr);
}

void BindNodeVisitor::Visit(ManagedPointer<parser::FunctionExpression> expr) {
  BINDER_LOG_TRACE("Visiting FunctionExpression ...");
  SqlNodeVisitor::Visit(expr);

  // TODO: resolve against a table of built-in functions (name + argument SqlTypes -> function id
  // and return type). Until then, fail here: letting the call through would leave the expression
  // with an Invalid return type and break later stages in confusing ways.
  throw BINDER_EXCEPTION(fmt::format("function {}() does not exist", expr->GetFullName()),
                         ErrorCode::ERRCODE_UNDEFINED_FUNCTION);
}

void BindNodeVisitor::Visit(ManagedPointer<parser::OperatorExpression> expr) {
  BINDER_LOG_TRACE("Visiting OperatorExpression ...");
  SqlNodeVisitor::Visit(expr);

  const auto unify = [&] {
    return UnifyOperands(expr.CastManagedPointerTo<parser::AbstractExpression>(), 0,
                         expr->GetChildrenSize());
  };

  switch (expr->GetExpressionType()) {
  case parser::ExpressionType::OPERATOR_ROW: return; // each field keeps its own type
  case parser::ExpressionType::OPERATOR_NOT: CoerceToBoolean(expr->GetChild(0), "NOT"); break;
  case parser::ExpressionType::OPERATOR_IS_NULL:
  case parser::ExpressionType::OPERATOR_IS_NOT_NULL:
  case parser::ExpressionType::OPERATOR_EXISTS: break; // work on any type
  case parser::ExpressionType::OPERATOR_NULL_IF:
  case parser::ExpressionType::OPERATOR_COALESCE: // any type, but the same one
    if (!unify().has_value()) NullsToText(expr->GetChildren());
    break;
  case parser::ExpressionType::OPERATOR_CONCAT: {
    const auto type = unify();
    if (!type.has_value()) {
      NullsToText(expr->GetChildren());
    } else if (type->id != SqlTypeId::Varchar) {
      throw BINDER_EXCEPTION("|| needs text operands", ErrorCode::ERRCODE_DATATYPE_MISMATCH);
    }
    break;
  }
  default: { // + - * / % and unary minus
    const auto type = unify();
    if (!type.has_value() || !IsNumeric(type->id)) {
      throw BINDER_EXCEPTION("arithmetic needs numeric operands",
                             ErrorCode::ERRCODE_DATATYPE_MISMATCH);
    }
    break;
  }
  }

  expr->DeriveReturnValueType();
}

void BindNodeVisitor::Visit(ManagedPointer<parser::ParameterValueExpression> expr) {
  BINDER_LOG_TRACE("Visiting ParameterValueExpression ...");
  SqlNodeVisitor::Visit(expr);
  const auto parameters = sherpa_->GetParameters();
  if (parameters == nullptr || expr->GetValueIdx() >= parameters->size()) {
    throw BINDER_EXCEPTION(fmt::format("there is no parameter ${}", expr->GetValueIdx() + 1),
                           ErrorCode::ERRCODE_SYNTAX_ERROR);
  }
  const ManagedPointer<parser::ConstantValueExpression> param =
      ManagedPointer(&(*parameters)[expr->GetValueIdx()]);
  const auto desired_type =
      sherpa_->GetDesiredType(expr.CastManagedPointerTo<parser::AbstractExpression>());

  if (desired_type.GetTypeId() != SqlTypeId::Invalid)
    BinderUtil::CheckAndTryPromoteType(param, desired_type);

  expr->return_value_type_ = param->GetReturnValueType();
  sherpa_->SetDesiredParameterType(expr->GetValueIdx(), param->GetReturnValueType());
}

void BindNodeVisitor::Visit(ManagedPointer<parser::StarExpression> expr) {
  BINDER_LOG_TRACE("Visiting StarExpression ...");
  SqlNodeVisitor::Visit(expr);
}

void BindNodeVisitor::Visit(ManagedPointer<parser::TableStarExpression> expr) {
  BINDER_LOG_TRACE("Visiting TableStarExpression ...");
  (void)expr;
  throw BINDER_EXCEPTION("* is only supported directly in a SELECT list",
                         ErrorCode::ERRCODE_FEATURE_NOT_SUPPORTED);
}

void BindNodeVisitor::Visit(ManagedPointer<parser::SubqueryExpression> expr) {
  BINDER_LOG_TRACE("Visiting SubqueryExpression ...");
  SqlNodeVisitor::Visit(expr);

  expr->GetSubselect()->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());

  if (expr->GetKind() == parser::SubqueryKind::Scalar) {
    const auto &columns = expr->GetSubselect()->GetSelectColumns();
    if (columns.size() != 1) {
      throw BINDER_EXCEPTION("subquery must return only one column",
                             ErrorCode::ERRCODE_SYNTAX_ERROR);
    }
    expr->DeriveReturnValueType();
  }
}

void BindNodeVisitor::Visit(ManagedPointer<parser::TypeCastExpression> expr) {
  BINDER_LOG_TRACE("Visiting TypeCastExpression...");
  DB7_ASSERT(1 == expr->GetChildrenSize(), "TypeCastExpression should have exactly 1 child.");
  const auto child = expr->GetChild(0);
  const auto t = child->GetExpressionType();
  // Values known at bind time are converted in place; anything else stays a runtime cast.
  if (t == parser::ExpressionType::VALUE_CONSTANT || t == parser::ExpressionType::VALUE_PARAMETER) {
    sherpa_->SetDesiredType(child, expr->GetReturnValueType());
  }
  SqlNodeVisitor::Visit(expr);
}

void BindNodeVisitor::Visit(ManagedPointer<parser::GroupByDescription> node) {
  BINDER_LOG_TRACE("Visiting GroupByDescription ...");
  SqlNodeVisitor::Visit(node);
  for (auto &col : node->GetColumns()) {
    col->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
    if (GroupingChecker::ContainsAggregate(col, context_->GetDepth())) {
      throw BINDER_EXCEPTION("aggregate functions are not allowed in GROUP BY",
                             ErrorCode::ERRCODE_GROUPING_ERROR);
    }
    col->DeriveDepth();
    col->DeriveSubqueryFlag();
  }
  if (node->GetHaving() != nullptr) {
    node->GetHaving()->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
    CoerceToBoolean(node->GetHaving(), "HAVING");
    node->GetHaving()->DeriveDepth();
    node->GetHaving()->DeriveSubqueryFlag();
  }
}

void BindNodeVisitor::Visit(ManagedPointer<parser::JoinDefinition> node) {
  BINDER_LOG_TRACE("Visiting JoinDefinition ...");
  SqlNodeVisitor::Visit(node);
  const auto type = node->GetJoinType();

  const size_t left_begin = context_->GetTableCount();
  node->GetLeftTable()->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
  const size_t left_end = context_->GetTableCount();

  // RIGHT and FULL JOIN keep right rows that have no left row, so LATERAL can't read the left side.
  const bool hide_left = type == parser::JoinType::RIGHT || type == parser::JoinType::OUTER;
  if (hide_left) context_->HideTables(left_begin, left_end);
  node->GetRightTable()->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
  if (hide_left) context_->ShowTables();

  if (node->GetJoinCondition() != nullptr) {
    // ON can only use the two sides of its own join, not the tables written before it.
    context_->HideTables(0, left_begin);
    node->GetJoinCondition()->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
    context_->ShowTables();
    CoerceToBoolean(node->GetJoinCondition(), "JOIN/ON");
    if (GroupingChecker::ContainsAggregate(node->GetJoinCondition(), context_->GetDepth())) {
      throw BINDER_EXCEPTION("aggregate functions are not allowed in JOIN conditions",
                             ErrorCode::ERRCODE_GROUPING_ERROR);
    }
    node->GetJoinCondition()->DeriveDepth();
    node->GetJoinCondition()->DeriveSubqueryFlag();
  }
}

void BindNodeVisitor::Visit(ManagedPointer<parser::LimitDescription> node) {
  BINDER_LOG_TRACE("Visiting LimitDescription ...");
  SqlNodeVisitor::Visit(node);
  if (node->GetLimit() != nullptr) BindRowCount(node->GetLimit(), "LIMIT");
  if (node->GetOffset() != nullptr) BindRowCount(node->GetOffset(), "OFFSET");
}

// Binds the argument of LIMIT or OFFSET. It must be one number that is known before this query has
// its first row, so it can use subqueries and outer queries, but not the tables of this query.
void BindNodeVisitor::BindRowCount(ManagedPointer<parser::AbstractExpression> expr,
                                   const char *where) {
  const bool is_constant = expr->GetExpressionType() == parser::ExpressionType::VALUE_CONSTANT;
  if (is_constant) sherpa_->SetDesiredType(expr, SqlType(SqlTypeId::BigInt)); // also LIMIT '2'

  context_->HideTables(0, context_->GetTableCount());
  expr->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
  context_->ShowTables();
  expr->DeriveDepth();
  expr->DeriveSubqueryFlag();

  if (GroupingChecker::ContainsAggregate(expr, context_->GetDepth())) {
    throw BINDER_EXCEPTION(fmt::format("aggregate functions are not allowed in {}", where),
                           ErrorCode::ERRCODE_GROUPING_ERROR);
  }
  if (!IsIntegral(expr->GetReturnValueType().GetTypeId())) {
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

void BindNodeVisitor::Visit(ManagedPointer<parser::OrderByDescription> node) {
  BINDER_LOG_TRACE("Visiting OrderByDescription ...");
  // Visit(SelectStatement) binds the expressions, because it knows which ones are select items.
  SqlNodeVisitor::Visit(node);
}

void BindNodeVisitor::Visit(ManagedPointer<parser::TableRef> node) {
  BINDER_LOG_TRACE("Visiting TableRef ...");
  SqlNodeVisitor::Visit(node);
  InitTableRef(node);
  // ValidateDatabaseName(node->GetDatabaseName());

  if (node->GetSelect() != nullptr) {
    if (node->GetAlias().Empty()) {
      throw BINDER_EXCEPTION("Alias not found for query derived table",
                             ErrorCode::ERRCODE_UNDEFINED_TABLE);
    }

    node->GetSelect()->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
    // After binding it: inside (SELECT u.id ...) u, the name u still means the outer table.
    SetUniqueTableAlias(node);

    if (!node->IsCte()) {
      context_->AddNestedTable(node->GetAlias().GetName(), node->GetSelect()->GetSelectColumns(),
                               {});
    }
  } else if (node->GetJoin() != nullptr) {
    // Join
    node->GetJoin()->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
  } else if (!node->GetList().empty()) {
    // Multiple table
    for (auto &table : node->GetList()) {
      table->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
    }
  } else {
    // Single table
    SetUniqueTableAlias(node);
    if (sherpa_->HasCTETableName(node->GetTableName())) {
      // Copy CTE table's schema for this alias
      context_->AddCTETableAlias(node->GetTableName(), node->GetAlias().GetName());
    } else {
      // Not a CTE: AddRegularTable looks the table up and throws if it doesn't exist
      context_->AddRegularTable(catalog_, node);
    }
  }
}

void BindNodeVisitor::UnifyOrderByExpression(
    ManagedPointer<parser::OrderByDescription> order_by_description,
    const std::vector<ManagedPointer<parser::AbstractExpression>> &select_items) {
  auto &exprs = order_by_description->GetOrderByExpressions();
  auto size = order_by_description->GetOrderByExpressionsSize();
  for (size_t idx = 0; idx < size; idx++) {
    if (exprs[idx].Get()->GetExpressionType() == parser::ExpressionType::VALUE_CONSTANT) {
      auto constant_value_expression =
          exprs[idx].CastManagedPointerTo<parser::ConstantValueExpression>();
      SqlType type = constant_value_expression->GetReturnValueType();
      int64_t column_id = 0;
      switch (type.GetTypeId()) {
      case SqlTypeId::TinyInt:
      case SqlTypeId::SmallInt:
      case SqlTypeId::Integer:
      case SqlTypeId::BigInt: column_id = constant_value_expression->GetInteger().val_; break;
      // ORDER BY 1.5 used to truncate to column 1; Postgres rejects it, as the default case does.
      default:
        throw BINDER_EXCEPTION("non-integer constant in ORDER BY", ErrorCode::ERRCODE_SYNTAX_ERROR);
      }
      if (column_id < 1 || column_id > static_cast<int64_t>(select_items.size())) {
        throw BINDER_EXCEPTION(fmt::format("ORDER BY position \"{}\" is not in select list",
                                           std::to_string(column_id)),
                               ErrorCode::ERRCODE_UNDEFINED_COLUMN);
      }
      exprs[idx] = select_items[column_id - 1];
    } else if (exprs[idx].Get()->GetExpressionType() == parser::ExpressionType::COLUMN_VALUE) {
      auto column_value_expression =
          exprs[idx].CastManagedPointerTo<parser::ColumnValueExpression>();
      const Identifier &column_name = column_value_expression->GetColumnName();
      // GetTableAlias() returns a copy, so don't keep a reference into it.
      const bool has_table = !column_value_expression->GetTableAlias().Empty();
      if (!has_table && !column_name.empty()) {
        for (auto select_expression : select_items) {
          auto abstract_select_expression =
              select_expression.CastManagedPointerTo<parser::AbstractExpression>();
          if (abstract_select_expression->GetExpressionName() == column_name) {
            exprs[idx] = select_expression;
            break;
          }
        }
      }
    }
  }
}

void BindNodeVisitor::InitTableRef(const ManagedPointer<parser::TableRef> node) {
  if (node->table_info_ == nullptr) { node->table_info_ = std::make_unique<parser::TableInfo>(); }
}

// void BindNodeVisitor::ValidateDatabaseName(const std::string &db_name) {
//   if (!(db_name.empty())) {
//     const auto db_oid = catalog_->GetDatabaseOid(db_name);
//     if (db_oid == catalog::INVALID_DATABASE_OID)
//       throw BINDER_EXCEPTION(fmt::format("Database \"{}\" does not exist", db_name),
//                              ErrorCode::ERRCODE_UNDEFINED_DATABASE);
//     if (db_oid != catalog_->GetDatabaseOid())
//       throw BINDER_EXCEPTION("cross-database references are not implemented: ",
//                              ErrorCode::ERRCODE_FEATURE_NOT_SUPPORTED);
//   }
// }
// ValidateAndCorrectInsertValues: removed until the parser has an InsertStatement. The
// rewritten version (validate_insert_values.cpp) is ready to drop in at that point.

void BindNodeVisitor::SetUniqueTableAlias(ManagedPointer<parser::TableRef> node) {
  // We give all TableRefs a unique serial number so that we can differentiate between aliases with
  // the same name
  if (!node->GetAlias().IsSerialNoValid()) {
    node->GetAlias().SetSerialNo(sherpa_->GetUniqueTableAliasSerialNumber());
  }
  context_->AddTableAliasMapping(node->GetAlias().GetName(), node->GetAlias());
}

} // namespace db7::binder