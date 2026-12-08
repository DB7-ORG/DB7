#include "binder/bind_node_visitor.hpp"
#include "binder/binder_context.hpp"
#include "binder/binder_sherpa.hpp"
#include "binder/binder_util.hpp"
#include "catalog/catalog_accessor.hpp"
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
      if (cve->IsNull() && sherpa_->GetDesiredType(select_element) == SqlType(SqlTypeId::Invalid)) {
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
      if (new_select_list[ind]->GetReturnValueType() != union_cols[ind]->GetReturnValueType()) {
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

      // We need to update the table alias serial number to match that of the corresponding tableref
      // if there is one
      expr->SetTableAlias(context_->FindTableAlias(expr->GetTableAlias().GetName()));
      if (context_ != nullptr && context_->GetRegularTableObj(table_alias_name, expr, tuple)) {
        if (!BinderContext::ColumnInSchema(tuple, std::move(Identifier(col_name)))) {
          throw BINDER_EXCEPTION(fmt::format("column \"{}\" does not exist", col_name),
                                 shared::ErrorCode::ERRCODE_UNDEFINED_COLUMN);
        }
        BinderContext::SetColumnPosTuple(catalog_, col_name, tuple, expr);
      } else if (context_ == nullptr ||
                 !context_->CheckNestedTableColumn(table_alias, col_name, expr)) {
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
    if (parser::ExpressionType::OPERATOR_CAST == child->GetExpressionType()) {
      DB7_ASSERT(parser::ExpressionType::VALUE_CONSTANT == child->GetChild(0)->GetExpressionType(),
                 "We can only pull up ConstantValueExpression.");
      expr->SetChild(i, child->GetChild(0));
    }
  }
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

  std::vector<catalog::type_oid_t> arg_types;
  auto children = expr->GetChildren();
  arg_types.reserve(children.size());
  for (const auto &child : children) {
    arg_types.push_back(catalog_->GetTypeOidFromTypeId(child->GetReturnValueType()));
  }
  // TODO binder implement functions in cvatalog
  // auto proc_oid = catalog_->GetProcOid(expr->GetFuncName(), arg_types);
  // if (proc_oid == catalog::INVALID_PROC_OID) {
  //   throw BINDER_EXCEPTION("Procedure not registered",
  //                          shared::ErrorCode::ERRCODE_UNDEFINED_FUNCTION);
  // }

  // auto func_context = catalog_->GetFunctionContext(proc_oid);

  // expr->SetProcOid(proc_oid);
  // expr->SetReturnValueType(func_context->GetFunctionReturnType());
}

void BindNodeVisitor::Visit(ManagedPointer<parser::OperatorExpression> expr) {
  BINDER_LOG_TRACE("Visiting OperatorExpression ...");
  SqlNodeVisitor::Visit(expr);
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
  sherpa_->SetDesiredType(expr->GetChild(0), expr->GetReturnValueType());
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
      catalog_->GetTable(std::move(Identifier(node->GetTableName())));
      context_->AddRegularTable(catalog_, node, catalog_->GetDatabaseOid());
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
      case SqlTypeId::Double: column_id = constant_value_expression->GetReal().val_; break;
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
// void BindNodeVisitor::ValidateAndCorrectInsertValues(
//     ManagedPointer<parser::InsertStatement> node,
//     std::vector<ManagedPointer<parser::AbstractExpression>> *values,
//     const catalog::Schema &table_schema) {
//   auto insert_columns = node->GetInsertColumns();
//   auto num_schema_columns = table_schema.GetColumns().size();
//   auto num_insert_columns =
//       insert_columns->size(); // If unspecified by query, insert_columns is length 0.
//   // Validate input values.

//   // Value is a row (tuple) to insert.
//   size_t num_values = values->size();
//   // Test that they have the same number of columns.
//   {
//     bool is_insert_cols_specified = num_insert_columns != 0;
//     bool insert_cols_ok = is_insert_cols_specified && num_values == num_insert_columns;
//     bool insert_schema_ok = !is_insert_cols_specified && num_values == num_schema_columns;
//     if (!(insert_cols_ok || insert_schema_ok)) {
//       throw BINDER_EXCEPTION("Mismatch in number of insert columns and number of insert values.",
//                              shared::ErrorCode::ERRCODE_SYNTAX_ERROR);
//     }
//   }

//   std::vector<std::pair<catalog::Schema::Column, ManagedPointer<parser::AbstractExpression>>>
//   cols;

//   if (num_insert_columns == 0) {
//     // If the number of insert columns is zero, it is assumed that the tuple values are already
//     // schema ordered.
//     for (size_t i = 0; i < num_values; i++) {
//       auto pair = std::make_pair(table_schema.GetColumns()[i], (*values)[i]);
//       cols.emplace_back(pair);
//     }
//   } else {
//     // Otherwise, some insert columns were specified. Potentially not all and potentially out of
//     // order.
//     for (auto &schema_col : table_schema.GetColumns()) {
//       auto it = std::find(insert_columns->begin(), insert_columns->end(), schema_col.Name());
//       // Find the index of the current schema column.
//       if (it != insert_columns->end()) {
//         // TODO(harsh): This might need refactoring if it becomes a performance bottleneck.
//         auto index = std::distance(insert_columns->begin(), it);
//         auto pair = std::make_pair(schema_col, (*values)[index]);
//         cols.emplace_back(pair);
//       } else {
//         // Make a null value of the right type that we can either compare with the stored
//         expression
//         // or insert.
//         auto null_ex = std::make_unique<parser::ConstantValueExpression>(schema_col.Type(),
//                                                                          execution::sql::Val(true));

//         // TODO(WAN): We thought that you might be able to collapse these two cases into one,
//         since
//         // currently the catalog column's stored expression is always a NULL of the right type if
//         // not otherwise specified. However, this seems to make assumptions about the current
//         // implementation in plan_generator and also we want to throw an error if it is a
//         // non-NULLable column. We can leave it as it is right now.

//         // If the current schema column's index was not found, that means it was not specified by
//         // the user.
//         if (*schema_col.StoredExpression() != *null_ex) {
//           // First, check if there is a default value for that column.
//           std::unique_ptr<parser::AbstractExpression> cur_value =
//               schema_col.StoredExpression()->Copy();
//           auto pair = std::make_pair(schema_col, ManagedPointer(cur_value));
//           cols.emplace_back(pair);
//           sherpa_->GetParseResult()->AddExpression(std::move(cur_value));
//         } else if (schema_col.Nullable()) {
//           // If there is no default value, check if the column is NULLable, meaning we can insert
//           a
//           // NULL.
//           auto null_ex_mp =
//               ManagedPointer(null_ex).CastManagedPointerTo<parser::AbstractExpression>();
//           auto pair = std::make_pair(schema_col, null_ex_mp);
//           cols.emplace_back(pair);
//           // Note that in this case, we must move null_ex as we have taken a managed pointer to
//           it. sherpa_->GetParseResult()->AddExpression(std::move(null_ex));
//         } else {
//           // If none of the above cases could provide a value to be inserted, then we fail.
//           throw BINDER_EXCEPTION("Column not present, does not have a default and is
//           non-nullable.",
//                                  shared::ErrorCode::ERRCODE_SYNTAX_ERROR);
//         }
//       }
//     }

//     // We overwrite the original insert columns and values with the schema-ordered versions
//     // generated above.
//     values->clear();
//     for (auto &pair : cols) { values->emplace_back(pair.second); }
//   }

//   // TODO(WAN): with the sherpa, probably some of the above code can be cleaned up.

//   // Perform input type transformation validation on the schema-ordered values.
//   for (size_t i = 0; i < cols.size(); i++) {
//     auto ins_col = cols[i].first;
//     auto ins_val = cols[i].second;

//     auto ret_type = ins_val->GetReturnValueType();
//     auto expected_ret_type = ins_col.Type();

//     // Set the desired type to be whatever the schema says the type should be.
//     sherpa_->SetDesiredType(ins_val, expected_ret_type);

//     auto is_default_expression =
//         ins_val->GetExpressionType() == parser::ExpressionType::VALUE_DEFAULT;
//     if (is_default_expression) {
//       auto stored_expr = ins_col.StoredExpression()->Copy();
//       ins_val = ManagedPointer(stored_expr);
//       sherpa_->SetDesiredType(ManagedPointer(ins_val), ins_col.Type());
//       sherpa_->GetParseResult()->AddExpression(std::move(stored_expr));
//     }

//     auto is_cast_expression = ins_val->GetExpressionType() ==
//     parser::ExpressionType::OPERATOR_CAST; if (is_cast_expression) {
//       if (ret_type != expected_ret_type) {
//         throw BINDER_EXCEPTION(
//             "BindNodeVisitor tried to cast, but cast result type does not match the schema.",
//             shared::ErrorCode::ERRCODE_NUMERIC_VALUE_OUT_OF_RANGE);
//       }
//       auto child = ins_val->GetChild(0)->Copy();
//       ins_val = ManagedPointer(child);
//       // The child should have the expected return type from the CAST parent.
//       sherpa_->SetDesiredType(ins_val, expected_ret_type);
//       sherpa_->GetParseResult()->AddExpression(std::move(child));
//     }

//     ins_val->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
//     (*values)[i] = ins_val;
//   }
// }
void BindNodeVisitor::SetUniqueTableAlias(ManagedPointer<parser::TableRef> node) {
  // We give all TableRefs a unique serial number so that we can differentiate between aliases with
  // the same name
  if (!node->GetAlias().IsSerialNoValid()) {
    node->GetAlias().SetSerialNo(sherpa_->GetUniqueTableAliasSerialNumber());
  }
  context_->AddTableAliasMapping(node->GetAlias().GetName(), node->GetAlias());
}
} // namespace db7::binder