#include "binder/bind_node_visitor.hpp"
#include "binder/binder_context.hpp"
#include "binder/binder_sherpa.hpp"
#include "binder/binder_util.hpp"
#include "catalog/catalog_accessor.hpp"
#include "catalog/constraints/unique_constraint.hpp"
#include "parser/create_statements/create_statement.hpp"
#include "parser/create_statements/create_table_statement.hpp"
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
#include <cstdio>
#include <fmt/format.h> // adjust to your vendored fmt path

#ifdef DB7_ENABLE_BINDER_TRACE
#define BINDER_LOG_TRACE(...) ::fmt::print(stderr, "[binder] {}\n", ::fmt::format(__VA_ARGS__))
#else
#define BINDER_LOG_TRACE(...)                                                                      \
  do {                                                                                             \
    if (false) { (void)::fmt::format(__VA_ARGS__); }                                               \
  } while (0)
#endif

namespace db7::binder {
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

void BindNodeVisitor::Visit(ManagedPointer<parser::SelectStatement> node) {
  BINDER_LOG_TRACE("Visiting SelectStatement ...");
  SqlNodeVisitor::Visit(node);

  // Construct a new BinderContext from the current context;
  // SELECT is the only place we "descend" in this way
  BinderContext context(context_);
  context_ = ManagedPointer(&context);

  for (auto &ref : node->GetSelectWith()) {
    // Store CTE table name
    sherpa_->AddCTETableName(ref->GetAlias().GetName());

    if (!ref->HasSelect()) {
      ref->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
    } else {
      // Inductive CTEs are iterative/recursive CTEs that have a base
      // case and inductively build up the table; during this stage
      // of binding, we care about the inductive structure of the CTE
      // rather than its status as a syntactically-inductive CTE.
      const auto inductive = ref->IsStructurallyInductiveCte();
      // Get the schema for non-inductive CTEs
      if (!inductive) { ref->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>()); }
      std::vector<ManagedPointer<parser::AbstractExpression>> sel_cols{};
      // In the case of inductive CTEs, we need to visit the SELECT
      // statement in the base case so we have access to the columns
      auto base_case = ref->GetSelect()->GetUnionSelect();
      if (inductive && base_case) {
        // Here, we must be careful to check both the specified "type"
        // of the CTE in question, as well as whether the parsed CTE
        // actually adheres to the inductive form (base + inductive);
        // it is possible to declare a RECURSIVE CTE that does not
        // actually contain both a base case and a recursive case
        base_case->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
        sel_cols = base_case->GetSelectColumns();
      } else {
        sel_cols = ref->GetSelect()->GetSelectColumns();
      }

      const auto &column_aliases = ref->GetCteColumnAliases(); // Get aliases from TableRef
      auto columns = sel_cols;                                 // AbstractExpressions in select

      const auto num_aliases = column_aliases.size();
      const auto num_columns = columns.size();

      if (num_aliases > num_columns) {
        throw BINDER_EXCEPTION(
            fmt::format("WITH query {} has {} columns available but {} specified",
                        ref->GetAlias().GetName().GetIdentifierName(), num_columns, num_aliases),
            ErrorCode::ERRCODE_INVALID_SCHEMA_DEFINITION);
      }

      // Go through the SELECT statements inside the CTEs and set the alias for each column to the
      // desired column name Eg: `WITH cte(x) AS (SELECT 1)`      transforms to `WITH cte AS (SELECT
      // 1 as x)` Eg: `WITH cte AS (SELECT 1 as x, 2)` transforms to `WITH cte AS (SELECT 1 as x, 2
      // as ?column?)`
      std::vector<parser::AliasType> aliases{};
      for (std::size_t i = 0; i < num_aliases; i++) {
        const auto serial_no = parser::alias_oid_t(catalog_->GetNewTempOid());
        // column_aliases[i] is ref->cte_col_aliases_[i]: build the new alias before overwriting it
        parser::AliasType new_alias(column_aliases[i].GetName(), serial_no);
        columns[i]->SetAlias(new_alias);
        aliases.emplace_back(new_alias);
        ref->cte_col_aliases_[i] = std::move(new_alias);
      }

      for (std::size_t i = num_aliases; i < num_columns; ++i) {
        const auto serial_no = parser::alias_oid_t(catalog_->GetNewTempOid());
        // The derived expression name becomes the column's alias, i.e. a real identifier.
        auto new_alias = parser::AliasType(Identifier(columns[i]->GetExpressionName()), serial_no);
        if (new_alias.Empty()) { new_alias = parser::AliasType("?column?", serial_no); }
        columns[i]->SetAlias(new_alias);
        aliases.emplace_back(new_alias);
        ref->cte_col_aliases_.emplace_back(new_alias);
      }

      if (inductive) {
        std::size_t i = 0;
        for (auto &alias : ref->GetCteColumnAliases()) {
          ref->GetSelect()->GetSelectColumns()[i]->SetAlias(alias);
          ++i;
        }
      }

      // Add the CTE to the nested_table_alias_map
      context.AddCTETable(ref->GetAlias().GetName(), sel_cols, ref->GetCteColumnAliases());

      // Finally, visit the inductive case
      ref->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
    }
  }

  if (node->GetSelectTable() != nullptr) {
    node->GetSelectTable()->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
  }

  // WHERE
  if (node->GetSelectCondition() != nullptr) {
    node->GetSelectCondition()->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
    BinderUtil::ValidateWhereClause(node->GetSelectCondition());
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

  if (node->GetUnionSelect() != nullptr) {
    node->GetUnionSelect()->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());

    auto &union_cols = node->GetUnionSelect()->GetSelectColumns();
    if (new_select_list.size() != union_cols.size()) {
      throw BINDER_EXCEPTION("Mismatched schemas in union", ErrorCode::ERRCODE_DATATYPE_MISMATCH);
    }
    for (uint32_t ind = 0; ind < new_select_list.size(); ind++) {
      // SameType ignores nullability: a nullable and a NOT NULL INTEGER column can be unioned.
      if (!SqlType::SameType(new_select_list[ind]->GetReturnValueType(),
                             union_cols[ind]->GetReturnValueType())) {
        throw BINDER_EXCEPTION("Mismatched schemas in union", ErrorCode::ERRCODE_DATATYPE_MISMATCH);
      }
    }
  }
  node->SetDepth(context_->GetDepth());

  if (node->GetSelectOrderBy() != nullptr) {
    UnifyOrderByExpression(node->GetSelectOrderBy(), node->GetSelectColumns());
    node->GetSelectOrderBy()->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
  }

  context_ = context_->GetUpperContext();
}

void BindNodeVisitor::Visit(ManagedPointer<parser::VariableSetStatement> node) {
  BINDER_LOG_TRACE("Visiting VariableSetStatement ...");
  SqlNodeVisitor::Visit(node);
}

void BindNodeVisitor::Visit(ManagedPointer<parser::AggregateExpression> expr) {
  BINDER_LOG_TRACE("Visiting AggregateExpression ...");
  SqlNodeVisitor::Visit(expr);
  expr->DeriveReturnValueType();
}

void BindNodeVisitor::Visit(ManagedPointer<parser::CaseExpression> expr) {
  BINDER_LOG_TRACE("Visiting CaseExpression ...");
  SqlNodeVisitor::Visit(expr);
  for (size_t i = 0; i < expr->GetWhenClauseSize(); ++i) {
    expr->GetWhenClauseCondition(i)->Accept(
        ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
  }
}

void BindNodeVisitor::Visit(ManagedPointer<parser::ColumnValueExpression> expr) {
  BINDER_LOG_TRACE("Visiting ColumnValueExpression ...");
  SqlNodeVisitor::Visit(expr);

  // Before checking with the schema, cache the desired type that expr should have.
  auto desired_type =
      sherpa_->GetDesiredType(expr.CastManagedPointerTo<parser::AbstractExpression>());

  // TODO(Ling): consider remove precondition check if the *_oid_ will never be initialized till
  // binder
  //  That is, the object would not be initialized using ColumnValueExpression(database_oid,
  //  table_oid, column_oid) at this point
  if (expr->GetTableOid() == catalog::INVALID_TABLE_OID) {
    ManagedPointer<catalog::TableCatalogEntryBase> tuple;
    // A copy on purpose: SetTableAlias below replaces the expression's alias, and the checks
    // further down want the alias as it was written.
    const auto table_alias = expr->GetTableAlias();
    const Identifier &table_alias_name = table_alias.GetName();
    // Identifier compares case-insensitively, so the names need no lower-casing here.
    const Identifier &col_name = expr->GetColumnName();
    if (table_alias.Empty() && col_name.empty() &&
        expr->GetColumnOid() != catalog::INVALID_COLUMN_OID) {
      throw BINDER_EXCEPTION(fmt::format("ORDER BY position \"{}\" is not in select list",
                                         std::to_string(expr->GetColumnOid())),
                             ErrorCode::ERRCODE_UNDEFINED_COLUMN);
    }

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
  }

  // The schema is authoritative on what the type of this ColumnValueExpression should be, UNLESS
  // some specific type was already requested.
  desired_type =
      desired_type.GetTypeId() == SqlTypeId::Invalid ? expr->GetReturnValueType() : desired_type;
  sherpa_->SetDesiredType(expr.CastManagedPointerTo<parser::AbstractExpression>(), desired_type);
  sherpa_->CheckDesiredType(expr.CastManagedPointerTo<parser::AbstractExpression>());
}

bool BindNodeVisitor::NeedsConversion(const SqlType &from, const SqlType &to) {
  if (from.id != to.id) return true;
  return to.id == SqlTypeId::Decimal && (from.precision != to.precision || from.scale != to.scale);
}
std::optional<SqlType>
BindNodeVisitor::UnifyOperands(ManagedPointer<parser::AbstractExpression> expr, size_t first,
                               size_t last) {
  const auto skip = [](ManagedPointer<parser::AbstractExpression> c) {
    return c->GetExpressionType() == parser::ExpressionType::ROW_SUBQUERY;
  };

  // 1. Fold the operand types into one target type, ignoring NULLs and subqueries.
  std::optional<SqlType> target;
  for (size_t i = first; i < last; ++i) {
    const auto child = expr->GetChild(i);
    const SqlType t = child->GetReturnValueType();
    if (skip(child) || t.id == SqlTypeId::Invalid) continue;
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
  if (!target.has_value()) return std::nullopt; // all NULL

  // 2. Convert every operand that isn't already the target type.
  for (size_t i = first; i < last; ++i) {
    const auto child = expr->GetChild(i);
    if (skip(child)) continue;
    const SqlType ct = child->GetReturnValueType();
    const bool is_null = ct.id == SqlTypeId::Invalid;
    if (!is_null && !NeedsConversion(ct, *target)) continue;

    SqlType to = *target;

    if (child->GetExpressionType() == parser::ExpressionType::VALUE_CONSTANT) {
      BinderUtil::CheckAndTryPromoteType(
          child.CastManagedPointerTo<parser::ConstantValueExpression>(), to);
      continue;
    }
    if (is_null) continue; // untyped non-constant (e.g. unbound parameter): leave it

    std::vector<std::unique_ptr<parser::AbstractExpression>> cast_children;
    cast_children.emplace_back(child->Copy());
    auto cast = std::make_unique<parser::TypeCastExpression>(to, std::move(cast_children));
    expr->SetChild(i, ManagedPointer<parser::AbstractExpression>(cast.get()));
  }
  return target;
}

void BindNodeVisitor::Visit(ManagedPointer<parser::ComparisonExpression> expr) {
  BINDER_LOG_TRACE("Visiting ComparisonExpression ...");
  SqlNodeVisitor::Visit(expr);
  sherpa_->CheckDesiredType(expr.CastManagedPointerTo<parser::AbstractExpression>());
  sherpa_->SetDesiredTypePair(expr->GetChild(0), expr->GetChild(1));
  SqlNodeVisitor::Visit(expr);

  // If any of the operands are typecasts, the typecast children should have been casted by now.
  // Pull the children up.
  for (size_t i = 0; i < expr->GetChildrenSize(); ++i) {
    auto child = expr->GetChild(i);
    if (child->GetExpressionType() == parser::ExpressionType::OPERATOR_CAST &&
        child->GetChild(0)->GetExpressionType() == parser::ExpressionType::VALUE_CONSTANT) {
      expr->SetChild(i, child->GetChild(0));
    }
  }

  UnifyOperands(expr.CastManagedPointerTo<parser::AbstractExpression>(), 0,
                expr->GetChildrenSize());
}

void BindNodeVisitor::Visit(ManagedPointer<parser::ConjunctionExpression> expr) {
  BINDER_LOG_TRACE("Visiting ConjunctionExpression ...");
  SqlNodeVisitor::Visit(expr);
  sherpa_->CheckDesiredType(expr.CastManagedPointerTo<parser::AbstractExpression>());

  for (const auto child : expr->GetChildren()) {
    sherpa_->SetDesiredType(child, SqlType(SqlTypeId::Boolean));
  }
  SqlNodeVisitor::Visit(expr);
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

  switch (expr->GetExpressionType()) {
  case parser::ExpressionType::OPERATOR_NOT:
  case parser::ExpressionType::OPERATOR_IS_NULL:
  case parser::ExpressionType::OPERATOR_IS_NOT_NULL:
  case parser::ExpressionType::OPERATOR_EXISTS: break;
  default: // arithmetic, NULLIF, COALESCE
    UnifyOperands(expr.CastManagedPointerTo<parser::AbstractExpression>(), 0,
                  expr->GetChildrenSize());
    break;
  }

  expr->DeriveReturnValueType();
}

void BindNodeVisitor::Visit(ManagedPointer<parser::ParameterValueExpression> expr) {
  BINDER_LOG_TRACE("Visiting ParameterValueExpression ...");
  SqlNodeVisitor::Visit(expr);
  const ManagedPointer<parser::ConstantValueExpression> param =
      ManagedPointer(&((*(sherpa_->GetParameters()))[expr->GetValueIdx()]));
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
  if (context_ == nullptr || !context_->HasTables()) {
    throw BINDER_EXCEPTION("Invalid [Expression :: STAR].", ErrorCode::ERRCODE_SYNTAX_ERROR);
  }
}

void BindNodeVisitor::Visit(ManagedPointer<parser::TableStarExpression> expr) {
  BINDER_LOG_TRACE("Visiting TableStarExpression ...");
  SqlNodeVisitor::Visit(expr);
  if (context_ == nullptr || !context_->HasTables()) {
    throw BINDER_EXCEPTION("Invalid [Expression :: TABLE_STAR].", ErrorCode::ERRCODE_SYNTAX_ERROR);
  }
}

void BindNodeVisitor::Visit(ManagedPointer<parser::SubqueryExpression> expr) {
  BINDER_LOG_TRACE("Visiting SubqueryExpression ...");
  SqlNodeVisitor::Visit(expr);
  expr->GetSubselect()->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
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
  for (auto &col : node->GetColumns())
    col->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
  if (node->GetHaving() != nullptr)
    node->GetHaving()->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
}

void BindNodeVisitor::Visit(ManagedPointer<parser::JoinDefinition> node) {
  BINDER_LOG_TRACE("Visiting JoinDefinition ...");
  SqlNodeVisitor::Visit(node);
  // The columns in join condition can only bind to the join tables
  node->GetLeftTable()->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
  node->GetRightTable()->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
  node->GetJoinCondition()->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
}

void BindNodeVisitor::Visit(ManagedPointer<parser::LimitDescription> node) {
  BINDER_LOG_TRACE("Visiting LimitDescription ...");
  SqlNodeVisitor::Visit(node);
}

void BindNodeVisitor::Visit(ManagedPointer<parser::OrderByDescription> node) {
  BINDER_LOG_TRACE("Visiting OrderByDescription ...");
  SqlNodeVisitor::Visit(node);
  for (auto &expr : node->GetOrderByExpressions())
    if (expr != nullptr) expr->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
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

    SetUniqueTableAlias(node);
    // Save the previous context
    auto pre_context = context_;
    node->GetSelect()->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());

    // Restore the previous level context
    // TODO(WAN): who exactly should save and restore contexts?
    context_ = pre_context;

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

static ManagedPointer<parser::ColumnDefinition>
FindColumn(const std::vector<ManagedPointer<parser::ColumnDefinition>> &columns,
           const Identifier &name) {
  for (const auto col : columns) {
    if (col->GetColumnName() == name) { return col; }
  }
  return ManagedPointer<parser::ColumnDefinition>(nullptr);
}

static bool Contains(const std::vector<Identifier> &list, const Identifier &name) {
  for (const auto &item : list) {
    if (item == name) { return true; }
  }
  return false;
}

/** Returns the first name that appears twice in `names`, or nullptr if there is none. */
static const Identifier *FindDuplicate(const std::vector<Identifier> &names) {
  for (size_t i = 0; i < names.size(); i++) {
    for (size_t j = i + 1; j < names.size(); j++) {
      if (names[i] == names[j]) { return &names[i]; }
    }
  }
  return nullptr;
}

/**
 * A key is a list of columns that together are unique:
 * the PRIMARY KEY, or a UNIQUE constraint.
 */
using Key = std::vector<Identifier>;

/**
 * Returns true if `columns` are exactly the columns of `key`, in any order.
 *   key (a, b)  vs  columns (b, a)     -> true
 *   key (a, b)  vs  columns (a)        -> false  (only part of the key)
 *   key (a, b)  vs  columns (a, b, c)  -> false  (more than the key)
 * Both lists must be free of duplicates (checked before this is called).
 */
static bool IsSameColumnSet(const Key &key, const std::vector<Identifier> &columns) {
  if (key.size() != columns.size()) { return false; }
  for (const auto &col : columns) {
    if (!Contains(key, col)) { return false; }
  }
  return true;
}

static std::vector<Key> GetKeysOfNewTable(ManagedPointer<parser::CreateTableStatement> node) {
  std::vector<Key> keys;

  // Table-level PRIMARY (a, b): each one is a key.
  for (const auto &primary_key : node->GetPrimaryKeys()) { keys.push_back(primary_key); }

  // Table-level UNIQUE (a, b): each one is a key.
  for (const auto &unique_key : node->GetUniqueKeys()) { keys.push_back(unique_key); }

  return keys;
}

/** No two columns may have the same name. */
static void
ValidateColumnDuplicates(const std::vector<ManagedPointer<parser::ColumnDefinition>> &columns) {
  for (size_t i = 0; i < columns.size(); i++) {
    for (size_t j = i + 1; j < columns.size(); j++) {
      if (columns[i]->GetColumnName() == columns[j]->GetColumnName()) {
        throw BINDER_EXCEPTION(fmt::format("column \"{}\" specified more than once",
                                           columns[i]->GetColumnName().GetIdentifierName()),
                               ErrorCode::ERRCODE_DUPLICATE_COLUMN);
      }
    }
  }
}

/** Every column in `key` exists, and none is listed twice. `kind` is only used in the message. */
static void ValidateKeyColumns(const std::vector<ManagedPointer<parser::ColumnDefinition>> &columns,
                               const Key &key, std::string_view kind) {
  for (const auto &name : key) {
    if (FindColumn(columns, name) == nullptr) {
      throw BINDER_EXCEPTION(
          fmt::format("column \"{}\" named in key does not exist", name.GetIdentifierName()),
          ErrorCode::ERRCODE_UNDEFINED_COLUMN);
    }
  }
  if (const auto *dup = FindDuplicate(key)) {
    throw BINDER_EXCEPTION(
        fmt::format("column \"{}\" appears twice in {} constraint", dup->GetIdentifierName(), kind),
        ErrorCode::ERRCODE_DUPLICATE_COLUMN);
  }
}

/** Every table-level UNIQUE (a, b) names existing columns, each only once. */
static void ValidateUniqueKeys(ManagedPointer<parser::CreateTableStatement> node) {
  const auto columns = node->GetColumns();
  for (const auto &key : node->GetUniqueKeys()) { ValidateKeyColumns(columns, key, "unique"); }
}

static std::vector<Key> GetKeysOfExistingTable(const catalog::TableCatalogEntryBase &table) {
  std::vector<Key> keys;
  for (const auto &constraint : table.GetConstraints()) {
    if (constraint->type != catalog::ConstraintType::UNIQUE) { continue; }
    const auto &unique = constraint->Cast<catalog::UniqueConstraint>();
    keys.push_back(unique.GetColumnNames()); // PK and UNIQUE are both stored this way
  }
  return keys;
}

/**
 * Validates one FOREIGN KEY (src...) REFERENCES ref_table (ref...).
 *
 *   1. src and ref have the same number of columns
 *   2. ref has no duplicate columns
 *   3. the referenced table exists (or is the table being created)
 *   4. every src column exists in the new table
 *   5. every ref column exists in the referenced table
 *   6. the ref columns are exactly a PRIMARY KEY or UNIQUE key of the referenced table
 *   7. src[i] and ref[i] have the same type
 */
void BindNodeVisitor::ValidateForeignKey(ManagedPointer<parser::CreateTableStatement> node,
                                         ManagedPointer<parser::ForeignKeyDefinition> fk) {
  const auto columns = node->GetColumns();

  // An unqualified REFERENCES t(...) means the default schema.
  fk->SetDefaultSinkNamespaceIfEmpty();

  const auto &ref_namespace = fk->GetForeignKeySinkNamespaceName();
  auto ref_ns = catalog_->GetNamespace(ref_namespace);
  if (!ref_ns) {
    throw BINDER_EXCEPTION(
        fmt::format("schema \"{}\" does not exist", ref_namespace.GetIdentifierName()),
        ErrorCode::ERRCODE_INVALID_SCHEMA_NAME);
  }
  const auto &ref_table = fk->GetForeignKeySinkTableName();
  const auto &src = fk->GetForeignKeySources(); // FOREIGN KEY (src...)
  const auto &ref = fk->GetForeignKeySinks();   // REFERENCES t (ref...)

  // 1. Same number of columns on both sides.
  if (src.size() != ref.size()) {
    throw BINDER_EXCEPTION("number of referencing and referenced columns for foreign key disagree",
                           ErrorCode::ERRCODE_INVALID_FOREIGN_KEY);
  }

  // 2. No duplicates in REFERENCES t (...).
  if (FindDuplicate(ref) != nullptr) {
    throw BINDER_EXCEPTION("foreign key referenced-columns list must not contain duplicates",
                           ErrorCode::ERRCODE_INVALID_FOREIGN_KEY);
  }

  // 3. The referenced table exists. A table referencing itself does not exist yet,
  //    so it is checked against its own column definitions instead of the catalog.
  const bool self_ref =
      ref_table == node->GetTableName() && ref_namespace == node->GetNamespaceName();

  if (!self_ref && !catalog_->GetTable(*ref_ns, ref_table)) {
    throw BINDER_EXCEPTION(
        fmt::format("relation \"{}\" does not exist", ref_table.GetIdentifierName()),
        ErrorCode::ERRCODE_UNDEFINED_TABLE);
  }

  // 4. Every source column exists in the new table.
  for (const auto &name : src) {
    if (FindColumn(columns, name) == nullptr) {
      throw BINDER_EXCEPTION(
          fmt::format("column \"{}\" referenced in foreign key constraint does not exist",
                      name.GetIdentifierName()),
          ErrorCode::ERRCODE_UNDEFINED_COLUMN);
    }
  }

  // 5. Every referenced column exists. Remember its type for step 7.
  std::vector<SqlType> ref_types;
  std::vector<Key> keys;
  if (self_ref) {
    for (const auto &name : ref) {
      const auto col = FindColumn(columns, name);
      if (col == nullptr) {
        throw BINDER_EXCEPTION(
            fmt::format("column \"{}\" referenced in foreign key constraint does not exist",
                        name.GetIdentifierName()),
            ErrorCode::ERRCODE_UNDEFINED_COLUMN);
      }
      ref_types.push_back(col->GetValueType());
    }
    keys = GetKeysOfNewTable(node);
  } else {
    const auto parent = catalog_->GetTable(*ref_ns, ref_table);
    if (!parent) {
      throw BINDER_EXCEPTION(
          fmt::format("relation \"{}\" does not exists", node->GetTableName().GetIdentifierName()),
          ErrorCode::ERRCODE_UNDEFINED_TABLE);
    }
    for (const auto &name : ref) {
      auto opt_ptr = parent->GetColumns().TryGetColumn(name);
      if (!opt_ptr) {
        throw BINDER_EXCEPTION(
            fmt::format("column \"{}\" referenced in foreign key constraint does not exist",
                        name.GetIdentifierName()),
            ErrorCode::ERRCODE_UNDEFINED_COLUMN);
      }
      ref_types.push_back(opt_ptr->GetType());
    }
    keys = GetKeysOfExistingTable(*parent);
  }

  // 6. The referenced columns must be exactly one of the referenced table's keys.
  bool matches_a_key = false;
  for (const auto &key : keys) {
    if (IsSameColumnSet(key, ref)) {
      matches_a_key = true;
      break;
    }
  }

  if (!matches_a_key) {
    throw BINDER_EXCEPTION(
        fmt::format("there is no unique constraint matching given keys for referenced table \"{}\"",
                    ref_table.GetIdentifierName()),
        ErrorCode::ERRCODE_INVALID_FOREIGN_KEY);
  }

  // 7. Column types match pairwise: src[i] must have the same type as ref[i].
  for (size_t i = 0; i < src.size(); i++) {
    const auto src_col = FindColumn(columns, src[i]); // exists, checked in step 4
    if (src_col->GetValueType() != ref_types[i]) {
      throw BINDER_EXCEPTION(
          fmt::format("foreign key column \"{}\" type does not match referenced column \"{}\"",
                      src[i].GetIdentifierName(), ref[i].GetIdentifierName()),
          ErrorCode::ERRCODE_DATATYPE_MISMATCH);
    }
  }
}

static void ValidatePrimaryKey(ManagedPointer<parser::CreateTableStatement> node) {
  const auto &primary_keys = node->GetPrimaryKeys();
  if (primary_keys.empty()) { return; } // a primary key is optional

  if (primary_keys.size() > 1) {
    throw BINDER_EXCEPTION(fmt::format("multiple primary keys for table \"{}\" are not allowed",
                                       node->GetTableName().GetIdentifierName()),
                           ErrorCode::ERRCODE_INVALID_TABLE_DEFINITION);
  }

  const auto columns = node->GetColumns();
  const auto &key = primary_keys.front();
  ValidateKeyColumns(columns, key, "primary key");

  for (const auto &name : key) { FindColumn(columns, name)->SetNotNull(); }
}

bool BindNodeVisitor::CheckTableDoesntExist(ManagedPointer<parser::CreateTableStatement> node) {

  // ValidateDatabaseName(node->GetDatabaseName());

  auto ns = catalog_->GetNamespace(node->GetNamespaceName());
  if (!ns) {
    throw BINDER_EXCEPTION(
        fmt::format("schema \"{}\" does not exist", node->GetNamespaceName().GetIdentifierName()),
        ErrorCode::ERRCODE_INVALID_SCHEMA_NAME);
  }

  if (catalog_->GetTable(*ns, node->GetTableName())) {
    if (node->IsIfNotExists()) {
      context_ = context_->GetUpperContext();
      return false;
    }
    throw BINDER_EXCEPTION(
        fmt::format("relation \"{}\" already exists", node->GetTableName().GetIdentifierName()),
        ErrorCode::ERRCODE_DUPLICATE_TABLE);
  }

  return true;
}

static void CheckDefaultContents(ManagedPointer<parser::AbstractExpression> expr) {
  using parser::ExpressionType; // adjust the namespace to yours
  switch (expr->GetExpressionType()) {
  case ExpressionType::COLUMN_VALUE:
    throw BINDER_EXCEPTION("cannot use column reference in DEFAULT expression",
                           ErrorCode::ERRCODE_INVALID_COLUMN_REFERENCE);
  case ExpressionType::ROW_SUBQUERY:
    throw BINDER_EXCEPTION("cannot use subquery in DEFAULT expression",
                           ErrorCode::ERRCODE_FEATURE_NOT_SUPPORTED);
  case ExpressionType::AGGREGATE_COUNT:
  case ExpressionType::AGGREGATE_SUM:
  case ExpressionType::AGGREGATE_MIN:
  case ExpressionType::AGGREGATE_MAX:
  case ExpressionType::AGGREGATE_AVG:
    throw BINDER_EXCEPTION("aggregate functions are not allowed in DEFAULT expressions",
                           ErrorCode::ERRCODE_GROUPING_ERROR);
  default: break;
  }
  for (const auto &child : expr->GetChildren()) { CheckDefaultContents(child); }
}

/** @param where "check constraint" or "DEFAULT expression", used in the message */
static void RejectSubqueriesAndAggregates(ManagedPointer<parser::AbstractExpression> expr,
                                          std::string_view where) {
  using parser::ExpressionType;
  switch (expr->GetExpressionType()) {
  case ExpressionType::ROW_SUBQUERY:
    throw BINDER_EXCEPTION(fmt::format("cannot use subquery in {}", where),
                           ErrorCode::ERRCODE_FEATURE_NOT_SUPPORTED);
  case ExpressionType::AGGREGATE_COUNT:
  case ExpressionType::AGGREGATE_SUM:
  case ExpressionType::AGGREGATE_MIN:
  case ExpressionType::AGGREGATE_MAX:
  case ExpressionType::AGGREGATE_AVG:
    throw BINDER_EXCEPTION(fmt::format("aggregate functions are not allowed in {}s", where),
                           ErrorCode::ERRCODE_GROUPING_ERROR);
  default: break;
  }
  for (const auto &child : expr->GetChildren()) { RejectSubqueriesAndAggregates(child, where); }
}

static void CheckDefaultType(ManagedPointer<parser::ColumnDefinition> col) {
  const SqlType want = col->GetValueType();
  const SqlType have = col->GetDefaultExpression()->GetReturnValueType();

  if (have == want) { return; } // TODO must have matching types for now

  throw BINDER_EXCEPTION(
      fmt::format("column \"{}\" is of type {} but default expression is of type {}",
                  col->GetColumnName().GetIdentifierName(), SqlTypeName(want), SqlTypeName(have)),
      ErrorCode::ERRCODE_DATATYPE_MISMATCH);
}

static void ValidateCheckType(ManagedPointer<parser::AbstractExpression> check) {
  const SqlType type = check->GetReturnValueType();
  if (type.id == SqlTypeId::Boolean) { return; }
  throw BINDER_EXCEPTION(
      fmt::format("argument of CHECK must be type boolean, not type {}", SqlTypeName(type)),
      ErrorCode::ERRCODE_DATATYPE_MISMATCH);
}

void BindNodeVisitor::Visit(ManagedPointer<parser::CreateTableStatement> node) {
  BINDER_LOG_TRACE("Visiting CreateStatement ...");

  SqlNodeVisitor::Visit(node);

  DB7_ASSERT(context_ == nullptr, "CREATE should be a root (INSERT into CREATE?).");
  BinderContext context(nullptr);
  context_ = ManagedPointer(&context);

  node->SetDefaultNamespaceIfEmpty();

  DB7_ASSERT(node->GetCreateType() == parser::CreateStatement::CreateType::kTable, "invalid type");

  /** validates that database and namespace exist but table doesn't */
  if (!CheckTableDoesntExist(node)) { return; }

  /** validates no duplicates exist */
  ValidateColumnDuplicates(node->GetColumns());

  /** validates if there is correct amount of primary keys and checks if all key names exist */
  ValidatePrimaryKey(node);

  /** inserts table to context */
  context_->AddNewTable(node->GetTableName(), node->GetColumns());

  /** validate default expressions */
  for (const auto &col : node->GetColumns()) {
    if (col->GetDefaultExpression() == nullptr) { continue; }
    CheckDefaultContents(col->GetDefaultExpression());
    col->GetDefaultExpression()->Accept(
        ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
    CheckDefaultType(col);
  }

  /** validate check expressions */
  for (const auto check : node->GetChecks()) {
    DB7_ASSERT(check != nullptr, "Parser cant generate nullptr for this");
    RejectSubqueriesAndAggregates(check, "check constraint");
    check->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
    ValidateCheckType(check);
  }

  /** validate unique keys */
  ValidateUniqueKeys(node);

  /** validate foreign keys (foreign keys are matched against keys) */
  for (const auto fk : node->GetForeignKeys()) { ValidateForeignKey(node, fk); }

  context_ = context_->GetUpperContext();
}
} // namespace db7::binder
