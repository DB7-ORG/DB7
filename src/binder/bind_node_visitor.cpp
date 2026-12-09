#include "binder/bind_node_visitor.hpp"
#include "binder/binder_context.hpp"
#include "binder/binder_sherpa.hpp"
#include "binder/binder_util.hpp"
#include "catalog/catalog_accessor.hpp"
#include "parser/create_statement.hpp"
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

      auto column_aliases = ref->GetCteColumnAliases(); // Get aliases from TableRef
      auto columns = sel_cols;                          // AbstractExpressions in select

      const auto num_aliases = column_aliases.size();
      const auto num_columns = columns.size();

      if (num_aliases > num_columns) {
        throw BINDER_EXCEPTION(("WITH query " + ref->GetAlias().GetName() + " has " +
                                std::to_string(num_columns) + " columns available but " +
                                std::to_string(num_aliases) + " specified")
                                   .c_str(),
                               shared::ErrorCode::ERRCODE_INVALID_SCHEMA_DEFINITION);
      }

      // Go through the SELECT statements inside the CTEs and set the alias for each column to the
      // desired column name Eg: `WITH cte(x) AS (SELECT 1)`      transforms to `WITH cte AS (SELECT
      // 1 as x)` Eg: `WITH cte AS (SELECT 1 as x, 2)` transforms to `WITH cte AS (SELECT 1 as x, 2
      // as ?column?)`
      std::vector<parser::AliasType> aliases{};
      for (std::size_t i = 0; i < num_aliases; i++) {
        const auto serial_no = parser::alias_oid_t(catalog_->GetNewTempOid());
        columns[i]->SetAlias(parser::AliasType(column_aliases[i].GetName(), serial_no));
        aliases.emplace_back(parser::AliasType(column_aliases[i].GetName(), serial_no));
        ref->cte_col_aliases_[i] = parser::AliasType(column_aliases[i].GetName(), serial_no);
      }

      for (std::size_t i = num_aliases; i < num_columns; ++i) {
        const auto serial_no = parser::alias_oid_t(catalog_->GetNewTempOid());
        auto new_alias = parser::AliasType(columns[i]->GetExpressionName(), serial_no);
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
                               shared::ErrorCode::ERRCODE_SYNTAX_ERROR);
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
      throw BINDER_EXCEPTION("Mismatched schemas in union",
                             shared::ErrorCode::ERRCODE_DATATYPE_MISMATCH);
    }
    for (uint32_t ind = 0; ind < new_select_list.size(); ind++) {
      // SameType ignores nullability: a nullable and a NOT NULL INTEGER column can be unioned.
      if (!SqlType::SameType(new_select_list[ind]->GetReturnValueType(),
                             union_cols[ind]->GetReturnValueType())) {
        throw BINDER_EXCEPTION("Mismatched schemas in union",
                               shared::ErrorCode::ERRCODE_DATATYPE_MISMATCH);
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
    ManagedPointer<catalog::TableCatalogEntry> tuple;
    const auto &table_alias = expr->GetTableAlias();
    std::string table_alias_name = table_alias.GetName();
    std::string col_name = expr->GetColumnName();
    if (table_alias.Empty() && col_name.empty() &&
        expr->GetColumnOid() != catalog::INVALID_COLUMN_OID) {
      throw BINDER_EXCEPTION(fmt::format("ORDER BY position \"{}\" is not in select list",
                                         std::to_string(expr->GetColumnOid())),
                             shared::ErrorCode::ERRCODE_UNDEFINED_COLUMN);
    }
    // Convert all the names to lower cases
    std::transform(table_alias_name.begin(), table_alias_name.end(), table_alias_name.begin(),
                   ::tolower);
    std::transform(col_name.begin(), col_name.end(), col_name.begin(), ::tolower);

    // Table name not specified in the expression. Loop through all the table in the binder context.
    if (table_alias.Empty()) {
      if (context_ == nullptr || !context_->SetColumnPosTuple(catalog_, expr)) {
        throw BINDER_EXCEPTION(fmt::format("column \"{}\" does not exist", col_name),
                               shared::ErrorCode::ERRCODE_UNDEFINED_COLUMN);
      }
    } else {
      // Table name is present

      // A qualified column (t.a) with no FROM clause at all, e.g. SELECT t.a;
      if (context_ == nullptr) {
        throw BINDER_EXCEPTION(
            fmt::format("missing FROM-clause entry for table \"{}\"", table_alias_name),
            shared::ErrorCode::ERRCODE_UNDEFINED_TABLE);
      }

      // We need to update the table alias serial number to match that of the corresponding tableref
      // if there is one
      expr->SetTableAlias(context_->FindTableAlias(expr->GetTableAlias().GetName()));
      if (context_->GetRegularTableObj(table_alias_name, expr, tuple)) {
        if (!BinderContext::ColumnInSchema(tuple, Identifier(col_name))) {
          throw BINDER_EXCEPTION(fmt::format("column \"{}\" does not exist", col_name),
                                 shared::ErrorCode::ERRCODE_UNDEFINED_COLUMN);
        }
        BinderContext::SetColumnPosTuple(catalog_, col_name, tuple, expr);
      } else if (!context_->CheckNestedTableColumn(table_alias, col_name, expr)) {
        throw BINDER_EXCEPTION(
            fmt::format("Invalid table reference {}", expr->GetTableAlias().GetName()),
            shared::ErrorCode::ERRCODE_UNDEFINED_TABLE);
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
          shared::ErrorCode::ERRCODE_DATATYPE_MISMATCH);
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
  throw BINDER_EXCEPTION(fmt::format("function {}() does not exist", expr->GetFuncName()),
                         shared::ErrorCode::ERRCODE_UNDEFINED_FUNCTION);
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
    throw BINDER_EXCEPTION("Invalid [Expression :: STAR].",
                           shared::ErrorCode::ERRCODE_SYNTAX_ERROR);
  }
}

void BindNodeVisitor::Visit(ManagedPointer<parser::TableStarExpression> expr) {
  BINDER_LOG_TRACE("Visiting TableStarExpression ...");
  SqlNodeVisitor::Visit(expr);
  if (context_ == nullptr || !context_->HasTables()) {
    throw BINDER_EXCEPTION("Invalid [Expression :: TABLE_STAR].",
                           shared::ErrorCode::ERRCODE_SYNTAX_ERROR);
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
                             shared::ErrorCode::ERRCODE_UNDEFINED_TABLE);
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
      // Not a CTE, check whether it is a regular table
      const auto &ns = node->GetNamespaceName();
      if (ns.empty()) {
        catalog_->GetTable(Identifier(node->GetTableName()));
      } else {
        auto &namesp = catalog_->GetNamespace(Identifier(ns));
        catalog_->GetTable(namesp,
                           Identifier(node->GetTableName())); // adjust to your accessor's API
      }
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
        throw BINDER_EXCEPTION("non-integer constant in ORDER BY",
                               shared::ErrorCode::ERRCODE_SYNTAX_ERROR);
      }
      if (column_id < 1 || column_id > static_cast<int64_t>(select_items.size())) {
        throw BINDER_EXCEPTION(fmt::format("ORDER BY position \"{}\" is not in select list",
                                           std::to_string(column_id)),
                               shared::ErrorCode::ERRCODE_UNDEFINED_COLUMN);
      }
      exprs[idx] = select_items[column_id - 1];
    } else if (exprs[idx].Get()->GetExpressionType() == parser::ExpressionType::COLUMN_VALUE) {
      auto column_value_expression =
          exprs[idx].CastManagedPointerTo<parser::ColumnValueExpression>();
      std::string column_name = column_value_expression->GetColumnName();
      const std::string &table_name = column_value_expression->GetTableAlias().GetName();
      if (table_name.empty() && !column_name.empty()) {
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
//                              shared::ErrorCode::ERRCODE_UNDEFINED_DATABASE);
//     if (db_oid != catalog_->GetDatabaseOid())
//       throw BINDER_EXCEPTION("cross-database references are not implemented: ",
//                              shared::ErrorCode::ERRCODE_FEATURE_NOT_SUPPORTED);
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

void BindNodeVisitor::Visit(ManagedPointer<parser::CreateStatement> node) {
  BINDER_LOG_TRACE("Visiting CreateStatement ...");
  SqlNodeVisitor::Visit(node);

  DB7_ASSERT(context_ == nullptr, "CREATE should be a root (INSERT into CREATE?).");
  BinderContext context(nullptr);
  context_ = ManagedPointer(&context);

  auto create_type = node->GetCreateType();
  switch (create_type) {
  case parser::CreateStatement::CreateType::kDatabase:
    if (catalog_->GetDatabaseOid(node->GetDatabaseName()) != catalog::INVALID_DATABASE_OID) {
      throw BINDER_EXCEPTION(fmt::format("database \"{}\" already exists", node->GetDatabaseName()),
                             shared::ErrorCode::ERRCODE_DUPLICATE_DATABASE);
    }
    break;
  case parser::CreateStatement::CreateType::kTable:
    ValidateDatabaseName(node->GetDatabaseName());

    if (catalog_->GetTableOid(node->GetTableName()) != catalog::INVALID_TABLE_OID) {
      throw BINDER_EXCEPTION(fmt::format("relation \"{}\" already exists", node->GetTableName()),
                             shared::ErrorCode::ERRCODE_DUPLICATE_TABLE);
    }
    context_->AddNewTable(node->GetTableName(), node->GetColumns());
    for (const auto &col : node->GetColumns()) {
      if (col->GetDefaultExpression() != nullptr)
        col->GetDefaultExpression()->Accept(
            ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
      if (col->GetCheckExpression() != nullptr)
        col->GetCheckExpression()->Accept(
            ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
    }
    for (const auto &fk : node->GetForeignKeys()) {
      // foreign key does not have check exprssion nor default expression
      auto table_oid = catalog_->GetTableOid(fk->GetForeignKeySinkTableName());
      if (table_oid == catalog::INVALID_TABLE_OID) {
        throw BINDER_EXCEPTION("Foreign key referencing non-existing table",
                               shared::ErrorCode::ERRCODE_UNDEFINED_TABLE);
      }

      auto src = fk->GetForeignKeySources();
      auto ref = fk->GetForeignKeySinks();

      // TODO(Ling): assuming no composite key? Do we support create type?
      //  Where should we check uniqueness constraint
      if (src.size() != ref.size())
        throw BINDER_EXCEPTION(
            "Number of columns in foreign key does not match number of reference columns",
            shared::ErrorCode::ERRCODE_INVALID_FOREIGN_KEY);

      for (size_t i = 0; i < src.size(); i++) {
        auto ref_col = catalog_->GetSchema(table_oid).GetColumn(ref[i]);
        if (ref_col.Oid() == catalog::INVALID_COLUMN_OID) {
          throw BINDER_EXCEPTION("Foreign key referencing non-existing column",
                                 shared::ErrorCode::ERRCODE_INVALID_FOREIGN_KEY);
        }

        bool find = false;
        for (const auto &col : node->GetColumns()) {
          if (col->GetColumnName() == src[i]) {
            find = true;

            // check if their type matches
            if (ref_col.Type() != col->GetValueType())
              throw BINDER_EXCEPTION(
                  fmt::format(
                      "Foreign key source column {} type does not match reference column type",
                      src[i]),
                  shared::ErrorCode::ERRCODE_INVALID_FOREIGN_KEY);

            break;
          }
        }
        if (!find)
          throw BINDER_EXCEPTION(fmt::format("Cannot find column {} in foreign key source", src[i]),
                                 shared::ErrorCode::ERRCODE_INVALID_FOREIGN_KEY);
      }
    }
    break;
  case parser::CreateStatement::CreateType::kIndex:
    ValidateDatabaseName(node->GetDatabaseName());
    if (catalog_->GetTableOid(node->GetTableName()) == catalog::INVALID_TABLE_OID) {
      throw BINDER_EXCEPTION("Build index on non-existing table.",
                             shared::ErrorCode::ERRCODE_UNDEFINED_TABLE);
    }
    if (catalog_->GetIndexOid(node->GetIndexName()) != catalog::INVALID_INDEX_OID) {
      throw BINDER_EXCEPTION("This index already exists.",
                             shared::ErrorCode::ERRCODE_DUPLICATE_OBJECT);
    }
    context_->AddRegularTable(catalog_, db_oid_, node->GetNamespaceName(), node->GetTableName(),
                              node->GetTableName());

    for (auto &attr : node->GetIndexAttributes()) {
      if (attr.HasExpr()) {
        attr.GetExpression()->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
      } else {
        // TODO(Matt): can an index attribute definition ever reference multiple tables? I don't
        // think so. We should probably move this out of the loop.
        auto tb_oid = catalog_->GetTableOid(node->GetTableName());
        if (!BinderContext::ColumnInSchema(catalog_->GetSchema(tb_oid), attr.GetName()))
          throw BINDER_EXCEPTION(
              fmt::format("No such column specified by the index attribute {}", attr.GetName()),
              shared::ErrorCode::ERRCODE_INVALID_OBJECT_DEFINITION);
      }
    }
    break;
  case parser::CreateStatement::CreateType::kTrigger:
    ValidateDatabaseName(node->GetDatabaseName());
    context_->AddRegularTable(catalog_, db_oid_, node->GetNamespaceName(), node->GetTableName(),
                              node->GetTableName());
    // TODO(Ling): I think there are rules on when the trigger can have OLD reference
    //  and when it can have NEW reference, but I'm not sure how it actually works... need to add
    //  those check later
    context_->AddRegularTable(catalog_, db_oid_, node->GetNamespaceName(), node->GetTableName(),
                              "old");
    context_->AddRegularTable(catalog_, db_oid_, node->GetNamespaceName(), node->GetTableName(),
                              "new");
    if (node->GetTriggerWhen() != nullptr)
      node->GetTriggerWhen()->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
    break;
  case parser::CreateStatement::CreateType::kSchema:
    // nothing for binder to handler
    break;
  case parser::CreateStatement::CreateType::kView:
    ValidateDatabaseName(node->GetDatabaseName());
    DB7_ASSERT(node->GetViewQuery() != nullptr, "View requires a query");
    node->GetViewQuery()->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
    break;
  }

  context_ = context_->GetUpperContext();
}
} // namespace db7::binder
