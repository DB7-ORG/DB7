#include "optimizer/query_to_operator_transformer.hpp"
#include "binder/grouping_checker.hpp"
#include "catalog/catalog_accessor.hpp"
#include "catalog/constraints/foreign_key_constraint.hpp"
#include "catalog/constraints/unique_constraint.hpp"
#include "catalog/objects/create_table_info.hpp"
#include "optimizer/logical_operators.hpp"
#include "optimizer/optimizer_common.hpp"
#include "parser/create_statements/create_statement.hpp"
#include "parser/create_statements/create_table_statement.hpp"
#include "parser/expression_util.hpp"
#include "parser/expressions//subquery_expression.hpp"
#include "parser/expressions/column_value_expression.hpp"
#include "parser/expressions/comparison_expression.hpp"
#include "parser/expressions/type_cast_expression.hpp"
#include "parser/parse_result.hpp"

#include <algorithm>

namespace db7::optimizer {
namespace {

using ExprPtr = std::unique_ptr<parser::AbstractExpression>;

// These keep the aliases of subqueries apart from the serials that the binder gives to tables.
constexpr parser::alias_oid_t kSubqueryBit = parser::alias_oid_t(1) << 63;
constexpr parser::alias_oid_t kSubqueryRowsBit = parser::alias_oid_t(1) << 62;

ExprPtr CastTo(ExprPtr expr, const SqlType &type) {
  if (expr->GetReturnValueType() == type) return expr;
  std::vector<ExprPtr> children;
  children.push_back(std::move(expr));
  return std::make_unique<parser::TypeCastExpression>(type, std::move(children));
}

// x = column, for x IN (SELECT column ...). The binder already gave x the common type.
ExprPtr MakeEqual(ExprPtr x, ExprPtr column) {
  const SqlType type = x->GetReturnValueType();
  std::vector<ExprPtr> children;
  children.push_back(std::move(x));
  children.push_back(CastTo(std::move(column), type));
  return std::make_unique<parser::ComparisonExpression>(parser::ExpressionType::COMPARE_EQUAL,
                                                        std::move(children));
}

} // namespace

QueryToOperatorTransformer::QueryToOperatorTransformer(
    QueryArena &arena, ManagedPointer<catalog::CatalogAccessor> catalog,
    ManagedPointer<parser::ParseResult> parse_result)
    : arena_(arena), catalog_(catalog), parse_result_(parse_result) {}

// TODO belongs in the binder, move it later
void ValidateFkActionType(ManagedPointer<parser::ForeignKeyDefinition> fk) {
  auto is_default_action = [](parser::FKConstrActionType a) {
    return a == parser::FKConstrActionType::INVALID || a == parser::FKConstrActionType::NOACTION ||
           a == parser::FKConstrActionType::RESTRICT_;
  };
  if (!is_default_action(fk->GetDeleteAction()) || !is_default_action(fk->GetUpdateAction()) ||
      fk->GetMatchType() != parser::FKConstrMatchType::SIMPLE) {
    throw std::runtime_error("FOREIGN KEY actions / MATCH FULL are not supported");
  }
}

void QueryToOperatorTransformer::Visit(ManagedPointer<parser::CreateTableStatement> op) {

  OPTIMIZER_LOG_TRACE("Transforming CreateStatement to operators ...");
  transaction::TransactionContext &txn_context = catalog_->GetTxn();

  auto info = txn_context.Arena().New<catalog::CreateTableInfo>(
      catalog_->GetCatalogName(), op->GetNamespaceName(), op->GetTableName());
  catalog::ColumnList columns;
  for (const auto &col : op->GetColumns()) {
    columns.AddColumn({col->GetColumnName(), col->GetValueType()});
  }
  info->columns = std::move(columns);

  std::vector<std::unique_ptr<catalog::Constraint>> constraints;
  const auto cols = op->GetColumns();

  for (const auto fk : op->GetForeignKeys()) {
    ValidateFkActionType(fk);

    catalog::ForeignKeyInfo fk_info;
    fk_info.schema = fk->GetSinkNamespace();
    fk_info.table = fk->GetSinkTable();
    const bool self_ref =
        fk_info.table == op->GetTableName() && fk_info.schema == op->GetNamespaceName();
    fk_info.type = self_ref ? catalog::ForeignKeyType::FK_TYPE_SELF_REFERENCE_TABLE
                            : catalog::ForeignKeyType::FK_TYPE_FOREIGN_KEY_TABLE;

    const std::vector<Identifier> &fk_columns = fk->GetSources();
    const std::vector<Identifier> &pk_columns = fk->GetSinks();
    fk_info.fk_keys = fk->GetForeignIds();
    fk_info.pk_keys = fk->GetPrimaryIds();

    auto cons = std::make_unique<catalog::ForeignKeyConstraint>(pk_columns, fk_columns, fk_info);
    info->constraints.push_back(std::move(cons));
  }

  for (const auto &pk : op->GetPrimaryKeys()) {
    auto cons = std::make_unique<catalog::UniqueConstraint>(pk, true);
    info->constraints.push_back(std::move(cons));
  }

  for (const auto &uq : op->GetUniqueKeys()) {
    auto cons = std::make_unique<catalog::UniqueConstraint>(uq, false);
    info->constraints.push_back(std::move(cons));
  }

  // TODO
  //  for (const auto &col : op->GetColumns()) {
  //    auto cons = std::make_unique<catalog::NotNullConstraint>(col->IsNullable()...);
  //    info->constraints.push_back(std::move(cons));
  //  }

  // for (const auto check : op->GetChecks()) {
  //   auto cons = std::make_unique<catalog::CheckConstraint>(check);
  //   info->constraints.push_back(std::move(cons));
  // }

  // TODO operator created using make is leaking memory
  auto node = LogicalCreateTable::Make(ManagedPointer(info), arena_);
  output_expr_ = std::make_unique<OperatorNode>(
      std::move(node), std::vector<std::unique_ptr<AbstractOptimizerNode>>{}, arena_);
}

// Makes op the new root, with the current plan as its only child.
void QueryToOperatorTransformer::Wrap(Operator op) {
  std::vector<std::unique_ptr<AbstractOptimizerNode>> children;
  children.push_back(std::move(output_expr_));
  output_expr_ = std::make_unique<OperatorNode>(std::move(op), std::move(children), arena_);
}

void QueryToOperatorTransformer::Visit(ManagedPointer<parser::SelectStatement> node) {

  OPTIMIZER_LOG_TRACE("Transforming SelectStatement to operators ...");

  // FROM
  if (node->GetSelectTable() != nullptr) {
    node->GetSelectTable()->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
  } else {
    auto node = LogicalGet::Make(arena_);
    output_expr_ = std::make_unique<OperatorNode>(
        std::move(node), std::vector<std::unique_ptr<AbstractOptimizerNode>>{}, arena_);
  }

  // WHERE
  if (node->GetSelectCondition() != nullptr) {
    OPTIMIZER_LOG_TRACE("Collecting predicates ...");
    std::vector<AnnotatedExpression> predicates;
    CollectPredicates(node->GetSelectCondition(), &predicates);
    DB7_ASSERT(predicates.size() > 0, "Atleast one must exist");
    Wrap(LogicalFilter::Make(arena_, std::move(predicates)));
  }

  // GROUP BY
  if (binder::GroupingChecker::IsGrouped(node, node->GetDepth())) {
    OPTIMIZER_LOG_TRACE("Handling aggregation in SelectStatement ...");

    const auto group_by = node->GetSelectGroupBy();

    std::vector<ManagedPointer<parser::AbstractExpression>> columns; // empty = one big group
    if (group_by != nullptr) {
      for (const auto &col : group_by->GetColumns()) {
        if (col->HasSubquery()) {
          throw OPTIMIZER_EXCEPTION("Subqueries in GROUP BY not supported");
        }
        columns.emplace_back(col);
      }
    }

    // sum((SELECT ...)) needs the subquery's result for every row, so join it before grouping
    for (const auto &col : node->GetSelectColumns()) AddJoinsInAggregates(col);
    if (group_by != nullptr && group_by->GetHaving() != nullptr) {
      AddJoinsInAggregates(group_by->GetHaving());
    }
    if (node->GetSelectOrderBy() != nullptr) {
      for (const auto &expr : node->GetSelectOrderBy()->GetOrderByExpressions()) {
        AddJoinsInAggregates(expr);
      }
    }

    Wrap(LogicalAggregateAndGroupBy::Make(arena_, std::move(columns)));

    if (group_by != nullptr && group_by->GetHaving() != nullptr) {
      std::vector<AnnotatedExpression> having;
      CollectPredicates(group_by->GetHaving(), &having);
      Wrap(LogicalFilter::Make(arena_, std::move(having)));
    }
  }

  // SELECT list, with a join for each subquery in it
  auto output = node->GetSelectColumns();
  for (const auto &col : output) AddSubqueryJoins(col);

  // DISTINCT
  if (node->IsSelectDistinct()) {
    auto columns = output;
    Wrap(LogicalDistinct::Make(arena_, std::move(columns)));
  }

  if (node->GetSelectWith().size() != 0) { throw OPTIMIZER_EXCEPTION("WITH not supported"); }

  // ORDER BY, LIMIT and OFFSET. Below the projection, because ORDER BY can use any column.
  if (node->GetSelectOrderBy() != nullptr || node->GetSelectLimit() != nullptr) {
    AddLimit(node->GetSelectOrderBy(), node->GetSelectLimit());
  }

  Wrap(LogicalProjection::Make(arena_, std::move(output)));
}

void QueryToOperatorTransformer::AddLimit(ManagedPointer<parser::OrderByDescription> order_by,
                                          ManagedPointer<parser::LimitDescription> limit) {
  std::vector<ManagedPointer<parser::AbstractExpression>> sort_exprs;
  std::vector<OrderByOrderingType> sort_directions;
  if (order_by != nullptr) {
    sort_exprs = order_by->GetOrderByExpressions();
    for (const auto type : order_by->GetOrderByTypes()) {
      sort_directions.push_back(type == parser::kOrderAsc ? OrderByOrderingType::ASC
                                                          : OrderByOrderingType::DESC);
    }
  }
  const auto count = limit == nullptr ? nullptr : limit->GetLimit();
  const auto offset = limit == nullptr ? nullptr : limit->GetOffset();

  // LIMIT (SELECT ...) is a scalar subquery like any other: its join adds the number to every row.
  for (const auto &expr : sort_exprs) AddSubqueryJoins(expr);
  if (offset != nullptr) AddSubqueryJoins(offset);
  if (count != nullptr) AddSubqueryJoins(count);

  Wrap(
      LogicalLimit::Make(arena_, offset, count, std::move(sort_exprs), std::move(sort_directions)));
}

void QueryToOperatorTransformer::Visit(ManagedPointer<parser::TableRef> node) {
  OPTIMIZER_LOG_TRACE("Transforming TableRef to operators ...");

  if (node->GetSelect() != nullptr) {
    // SELECT in the from clause

    // Visit the select first
    node->GetSelect()->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());

    // Build the tree from select output
    auto columns = node->GetSelect()->GetSelectColumns();
    Wrap(LogicalQueryDerivedGet::Make(arena_, node->GetAlias(), std::move(columns)));
  } else if (node->GetJoin() != nullptr) {
    // Visit join predicates
    node->GetJoin()->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
  } else if (node->GetList().size() > 1) {
    // FROM a, b, c is a CROSS JOIN b CROSS JOIN c
    const auto tables = node->GetList();
    tables[0]->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
    for (size_t i = 1; i < tables.size(); i++) {
      AddJoin(parser::JoinType::INNER, tables[i], nullptr);
    }
  } else {
    // Signle table case
    auto op = LogicalGet::Make(arena_, node->GetTableName(), {}, node->GetAlias(), false);
    output_expr_ = std::make_unique<OperatorNode>(
        std::move(op), std::vector<std::unique_ptr<AbstractOptimizerNode>>{}, arena_);
  }
}

void QueryToOperatorTransformer::SplitPredicates(
    ManagedPointer<parser::AbstractExpression> expr,
    std::vector<ManagedPointer<parser::AbstractExpression>> *predicates) {
  if (expr == nullptr) { return; }

  if (expr->GetExpressionType() == parser::ExpressionType::CONJUNCTION_AND) {
    // Traverse down the expression tree along conjunction
    for (const auto &child : expr->GetChildren()) {
      QueryToOperatorTransformer::SplitPredicates(ManagedPointer(child), predicates);
    }
  } else {
    // Find an expression that is the child of conjunction expression
    predicates->push_back(expr);
  }
}

void QueryToOperatorTransformer::AddJoinsInAggregates(
    ManagedPointer<parser::AbstractExpression> expr) {
  if (!expr->HasSubquery()) return;
  const bool is_aggregate =
      parser::ExpressionUtil::IsAggregateExpression(expr->GetExpressionType());
  for (const auto &child : expr->GetChildren()) {
    is_aggregate ? AddSubqueryJoins(child) : AddJoinsInAggregates(child);
  }
}

void QueryToOperatorTransformer::AddSubqueryJoins(ManagedPointer<parser::AbstractExpression> expr) {
  if (!expr->HasSubquery()) return;

  // AddJoinsInAggregates already did these
  if (parser::ExpressionUtil::IsAggregateExpression(expr->GetExpressionType())) return;

  switch (expr->GetExpressionType()) {
  case parser::ExpressionType::OPERATOR_EXISTS:
    AddSubqueryJoin(expr->GetChild(0).CastManagedPointerTo<parser::SubqueryExpression>(),
                    DependentJoinType::MARK);
    return;
  case parser::ExpressionType::ROW_SUBQUERY:
    AddSubqueryJoin(expr.CastManagedPointerTo<parser::SubqueryExpression>(),
                    DependentJoinType::SINGLE);
    return;
  case parser::ExpressionType::OPERATOR_CASE_EXPR:
    throw OPTIMIZER_EXCEPTION("Subqueries inside CASE are not supported");
  case parser::ExpressionType::COMPARE_IN: {
    if (expr->GetChild(1)->GetExpressionType() != parser::ExpressionType::ROW_SUBQUERY) break;
    const auto subquery = expr->GetChild(1).CastManagedPointerTo<parser::SubqueryExpression>();
    if (subquery->GetKind() != parser::SubqueryKind::In) break; // a list: x IN ((SELECT ...), 2)
    AddInJoin(expr->GetChild(0), subquery);
    return;
  }
  default: break;
  }
  for (const auto &child : expr->GetChildren()) AddSubqueryJoins(child);
}

// EXISTS (SELECT ...) and a scalar (SELECT ...)
void QueryToOperatorTransformer::AddSubqueryJoin(
    ManagedPointer<parser::SubqueryExpression> subquery, DependentJoinType type) {
  // One join per subquery, also if two clauses share the expression, like in ORDER BY 1.
  if (subquery_aliases_.count(subquery.Get()) > 0) return;
  const auto select = subquery->GetSubselect();
  const auto alias = AddSubqueryAlias(subquery);

  auto left = std::move(output_expr_);
  select->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
  JoinSubquery(std::move(left), type, select->IsCorrelated(), alias, {});
}

// x IN (SELECT ...)
void QueryToOperatorTransformer::AddInJoin(ManagedPointer<parser::AbstractExpression> x,
                                           ManagedPointer<parser::SubqueryExpression> subquery) {
  if (subquery_aliases_.count(subquery.Get()) > 0) return;
  AddSubqueryJoins(x); // x can have subqueries of its own
  const auto select = subquery->GetSubselect();
  const auto alias = AddSubqueryAlias(subquery);

  auto left = std::move(output_expr_);
  select->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());

  // Give the subquery's columns a table name, so the predicates can refer to them.
  const parser::AliasType rows(Identifier(alias.GetName().GetIdentifierName() + ".rows"),
                               alias.GetSerialNo() | kSubqueryRowsBit);
  auto columns = select->GetSelectColumns();
  Wrap(LogicalQueryDerivedGet::Make(arena_, rows, std::move(columns)));

  JoinSubquery(std::move(left), DependentJoinType::MARK, select->IsCorrelated(), alias,
               MakeInPredicates(x, select, rows));
}

parser::AliasType
QueryToOperatorTransformer::AddSubqueryAlias(ManagedPointer<parser::SubqueryExpression> subquery) {
  const size_t id = subquery_aliases_.size() + 1;
  parser::AliasType alias(Identifier("subquery#" + std::to_string(id)), kSubqueryBit | id);
  subquery_aliases_.emplace(subquery.Get(), alias);
  return alias;
}

void QueryToOperatorTransformer::JoinSubquery(std::unique_ptr<OperatorNode> left,
                                              DependentJoinType type, bool is_correlated,
                                              const parser::AliasType &alias,
                                              std::vector<AnnotatedExpression> predicates) {
  DB7_ASSERT(left != nullptr, "A subquery join needs a left side");
  auto make_join = [&]() -> Operator {
    if (is_correlated) {
      return LogicalDependentJoin::Make(arena_, type, alias, std::move(predicates));
    }
    if (type == DependentJoinType::MARK) {
      return LogicalMarkJoin::Make(arena_, alias, std::move(predicates));
    }
    return LogicalSingleJoin::Make(arena_, alias, std::move(predicates));
  };

  std::vector<std::unique_ptr<AbstractOptimizerNode>> children;
  children.push_back(std::move(left));
  children.push_back(std::move(output_expr_));
  output_expr_ = std::make_unique<OperatorNode>(make_join(), std::move(children), arena_);
}

std::vector<AnnotatedExpression>
QueryToOperatorTransformer::MakeInPredicates(ManagedPointer<parser::AbstractExpression> x,
                                             ManagedPointer<parser::SelectStatement> select,
                                             const parser::AliasType &rows) {
  std::vector<ManagedPointer<parser::AbstractExpression>> fields{x};
  if (x->GetExpressionType() == parser::ExpressionType::OPERATOR_ROW) fields = x->GetChildren();

  std::vector<AnnotatedExpression> predicates;
  for (size_t i = 0; i < fields.size(); i++) {
    const auto column = select->GetSelectColumns()[i];
    auto equal = MakeEqual(CopyWithSubqueries(fields[i]),
                           std::make_unique<parser::ColumnValueExpression>(
                               rows, Identifier(column->GetExpressionName()),
                               column->GetReturnValueType(), parser::AliasType(),
                               catalog::MakeTempOid(static_cast<catalog::col_oid_t>(i))));
    ExtractPredicates(ManagedPointer(equal), &predicates);
    parse_result_->AddExpression(std::move(equal)); // it has to live as long as the plan
  }
  return predicates;
}

std::unique_ptr<parser::AbstractExpression>
QueryToOperatorTransformer::CopyWithSubqueries(ManagedPointer<parser::AbstractExpression> expr) {
  auto copy = expr->Copy();
  AddAliasesOfCopy(expr, ManagedPointer(copy));
  return copy;
}

void QueryToOperatorTransformer::AddAliasesOfCopy(
    ManagedPointer<parser::AbstractExpression> original,
    ManagedPointer<parser::AbstractExpression> copy) {
  if (const auto it = subquery_aliases_.find(original.Get()); it != subquery_aliases_.end()) {
    const parser::AliasType alias = it->second;
    subquery_aliases_.emplace(copy.Get(), alias);
  }
  for (size_t i = 0; i < original->GetChildrenSize(); i++) {
    AddAliasesOfCopy(original->GetChild(i), copy->GetChild(i));
  }
}

void QueryToOperatorTransformer::CollectPredicates(ManagedPointer<parser::AbstractExpression> expr,
                                                   std::vector<AnnotatedExpression> *predicates) {
  AddSubqueryJoins(expr);
  QueryToOperatorTransformer::ExtractPredicates(expr, predicates);
}

void QueryToOperatorTransformer::ExtractPredicates(
    ManagedPointer<parser::AbstractExpression> expr,
    std::vector<AnnotatedExpression> *annotated_predicates) {
  // Split a complex predicate into a set of predicates connected by AND.
  std::vector<ManagedPointer<parser::AbstractExpression>> predicates;
  QueryToOperatorTransformer::SplitPredicates(expr, &predicates);

  for (auto predicate : predicates) {
    std::unordered_set<parser::AliasType> table_alias_set;
    QueryToOperatorTransformer::GenerateTableAliasSet(predicate, &table_alias_set);

    // Deep copy expression to avoid memory leak
    annotated_predicates->push_back(AnnotatedExpression(predicate, std::move(table_alias_set)));
  }
}

void QueryToOperatorTransformer::GenerateTableAliasSet(
    const ManagedPointer<parser::AbstractExpression> expr,
    std::unordered_set<parser::AliasType> *table_alias_set) {
  if (expr->GetExpressionType() == parser::ExpressionType::COLUMN_VALUE) {
    table_alias_set->insert(
        expr.CastManagedPointerTo<const parser::ColumnValueExpression>()->GetTableAlias());
  } else if (expr->GetExpressionType() == parser::ExpressionType::ROW_SUBQUERY) {
    // Its result is a column of the join that AddSubqueryJoin made
    table_alias_set->insert(subquery_aliases_.at(expr.Get()));
  } else {
    for (const auto &child : expr->GetChildren()) {
      QueryToOperatorTransformer::GenerateTableAliasSet(child, table_alias_set);
    }
  }
}

bool QueryToOperatorTransformer::HasCorrelatedSubquery(
    ManagedPointer<parser::AbstractExpression> expr) {
  if (expr->GetExpressionType() == parser::ExpressionType::ROW_SUBQUERY) {
    const auto subquery = expr.CastManagedPointerTo<parser::SubqueryExpression>();
    // The x of x IN (SELECT ...) can come from the left side of the join.
    return subquery->GetKind() == parser::SubqueryKind::In ||
           subquery->GetSubselect()->IsCorrelated();
  }
  const auto children = expr->GetChildren();
  return std::any_of(children.begin(), children.end(),
                     [&](const auto &child) { return HasCorrelatedSubquery(child); });
}

bool QueryToOperatorTransformer::IsLateral(ManagedPointer<parser::TableRef> table) {
  if (table->GetSelect() != nullptr) return table->GetSelect()->IsCorrelated();
  if (table->GetJoin() != nullptr) {
    return IsLateral(table->GetJoin()->GetLeftTable()) ||
           IsLateral(table->GetJoin()->GetRightTable());
  }
  return false;
}

void QueryToOperatorTransformer::Visit(ManagedPointer<parser::JoinDefinition> node) {
  OPTIMIZER_LOG_TRACE("Transforming JoinDefinition to operators ...");
  node->GetLeftTable()->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
  AddJoin(node->GetJoinType(), node->GetRightTable(), node->GetJoinCondition());
}

void QueryToOperatorTransformer::AddJoin(parser::JoinType type,
                                         ManagedPointer<parser::TableRef> right_table,
                                         ManagedPointer<parser::AbstractExpression> condition) {
  auto left = std::move(output_expr_);
  right_table->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
  auto right = std::move(output_expr_);

  // The right side runs again for every left row if it uses left columns: in LATERAL, or in a
  // correlated subquery in ON.
  const bool is_dependent =
      IsLateral(right_table) || (condition != nullptr && HasCorrelatedSubquery(condition));

  if (type == parser::JoinType::RIGHT) { // a RIGHT JOIN b is b LEFT JOIN a
    std::swap(left, right);
    type = parser::JoinType::LEFT;
  }

  // Subqueries in ON are joined to the right side, so the condition can use their results.
  std::vector<AnnotatedExpression> predicates;
  if (condition != nullptr) {
    output_expr_ = std::move(right);
    CollectPredicates(condition, &predicates);
    right = std::move(output_expr_);
  }

  auto make_join = [&]() -> Operator {
    if (is_dependent) {
      if (type != parser::JoinType::INNER && type != parser::JoinType::LEFT) {
        throw OPTIMIZER_EXCEPTION("Correlated subqueries in ON of a full join are not supported");
      }
      const auto dependent_type =
          type == parser::JoinType::INNER ? DependentJoinType::INNER : DependentJoinType::LEFT;
      return LogicalDependentJoin::Make(arena_, dependent_type, {}, std::move(predicates));
    }
    switch (type) {
    case parser::JoinType::INNER: return LogicalInnerJoin::Make(arena_, std::move(predicates));
    case parser::JoinType::LEFT: return LogicalLeftJoin::Make(arena_, std::move(predicates));
    case parser::JoinType::OUTER: return LogicalOuterJoin::Make(arena_, std::move(predicates));
    case parser::JoinType::SEMI: return LogicalSemiJoin::Make(arena_, std::move(predicates));
    default: throw std::runtime_error("Join type invalid");
    }
  };

  std::vector<std::unique_ptr<AbstractOptimizerNode>> children;
  children.push_back(std::move(left));
  children.push_back(std::move(right));
  output_expr_ = std::make_unique<OperatorNode>(make_join(), std::move(children), arena_);
}

} // namespace db7::optimizer