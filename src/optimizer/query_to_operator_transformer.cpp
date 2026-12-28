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

#include <algorithm>

namespace db7::optimizer {

QueryToOperatorTransformer::QueryToOperatorTransformer(
    QueryArena &arena, ManagedPointer<catalog::CatalogAccessor> catalog,
    ManagedPointer<parser::ParseResult> parse_result)
    : arena_(arena), catalog_(catalog), parse_result_(parse_result) {
  (void)parse_result_; // TODO remove later
}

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
  if (RequireAggregation(node)) {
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

  // LIMIT
  if (node->GetSelectLimit() != nullptr || node->GetSelectWith().size() != 0) {
    OPTIMIZER_LOG_TRACE("Handling aggregation in SelectStatement ...");
    throw OPTIMIZER_EXCEPTION("Limit/ With not supported");
  }

  if (node->GetSelectOrderBy() != nullptr) { throw OPTIMIZER_EXCEPTION("ORDER BY not supported"); }

  Wrap(LogicalProjection::Make(arena_, std::move(output)));
}

void QueryToOperatorTransformer::Visit(ManagedPointer<parser::TableRef> node) {
  OPTIMIZER_LOG_TRACE("Transforming TableRef to operators ...");

  if (node->GetSelect() != nullptr) {
    // SELECT in the from clause
    if (node->GetSelect()->IsCorrelated()) { throw OPTIMIZER_EXCEPTION("LATERAL not supported"); }

    // Visit the select first
    node->GetSelect()->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());

    // Build the tree from select output
    auto columns = node->GetSelect()->GetSelectColumns();
    Wrap(LogicalQueryDerivedGet::Make(arena_, node->GetAlias(), std::move(columns)));
  } else if (node->GetJoin() != nullptr) {
    // Visit join predicates
    node->GetJoin()->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
  } else if (node->GetList().size() > 1) {
    // Visit the first table (FROM), and then add others as plain join
    // building a left deep tree
    node->GetList().at(0)->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
    auto prev_expr = std::move(output_expr_);
    for (size_t i = 1; i < node->GetList().size(); i++) {
      auto list_elem = node->GetList().at(i);
      list_elem->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
      auto op = LogicalInnerJoin::Make(arena_);
      auto join_expr = std::make_unique<OperatorNode>(
          std::move(op), std::vector<std::unique_ptr<AbstractOptimizerNode>>{}, arena_);
      join_expr->PushChild(std::move(prev_expr));
      join_expr->PushChild(std::move(output_expr_));
      DB7_ASSERT(join_expr->GetChildren().size() == 2,
                 "The join expr should have exactly 2 elements");
      prev_expr = std::move(join_expr);
    }
    output_expr_ = std::move(prev_expr);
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

void QueryToOperatorTransformer::AddSubqueryJoins(ManagedPointer<parser::AbstractExpression> expr) {
  if (!expr->HasSubquery()) return;

  if (parser::ExpressionUtil::IsAggregateExpression(expr->GetExpressionType())) {
    throw OPTIMIZER_EXCEPTION("Subqueries inside aggregate functions are not supported");
  }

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
  case parser::ExpressionType::COMPARE_IN:
    if (expr->GetChild(1)->GetExpressionType() == parser::ExpressionType::ROW_SUBQUERY) {
      throw OPTIMIZER_EXCEPTION("IN (SELECT ...) is not supported yet");
    }
    break;
  default: break;
  }
  for (const auto &child : expr->GetChildren()) AddSubqueryJoins(child);
}

void QueryToOperatorTransformer::AddSubqueryJoin(
    ManagedPointer<parser::SubqueryExpression> subquery, DependentJoinType type) {
  DB7_ASSERT(output_expr_ != nullptr, "A subquery join needs a left side");
  const auto select = subquery->GetSubselect();
  const size_t id = subquery_aliases_.size() + 1;
  // The top bit keeps it apart from the serials that the binder gives to tables
  constexpr parser::alias_oid_t kSubqueryBit = parser::alias_oid_t(1) << 63;
  const parser::AliasType alias(Identifier("subquery#" + std::to_string(id)), kSubqueryBit | id);
  subquery_aliases_.emplace(subquery.Get(), alias);

  std::vector<std::unique_ptr<AbstractOptimizerNode>> children;
  children.push_back(std::move(output_expr_)); // left: the plan so far
  select->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
  children.push_back(std::move(output_expr_)); // right: the subquery

  auto make_join = [&]() -> Operator {
    if (select->IsCorrelated()) return LogicalDependentJoin::Make(arena_, type, alias);
    if (type == DependentJoinType::MARK) return LogicalMarkJoin::Make(arena_, alias);
    return LogicalSingleJoin::Make(arena_, alias);
  };
  output_expr_ = std::make_unique<OperatorNode>(make_join(), std::move(children), arena_);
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

void QueryToOperatorTransformer::SetJoin(Operator join, std::unique_ptr<OperatorNode> left,
                                         std::unique_ptr<OperatorNode> right) {
  std::vector<std::unique_ptr<AbstractOptimizerNode>> children;
  children.push_back(std::move(left));
  children.push_back(std::move(right));
  output_expr_ = std::make_unique<OperatorNode>(std::move(join), std::move(children), arena_);
}

bool QueryToOperatorTransformer::HasCorrelatedSubquery(
    ManagedPointer<parser::AbstractExpression> expr) {
  if (expr->GetExpressionType() == parser::ExpressionType::ROW_SUBQUERY) {
    return expr.CastManagedPointerTo<parser::SubqueryExpression>()->GetSubselect()->IsCorrelated();
  }
  const auto children = expr->GetChildren();
  return std::any_of(children.begin(), children.end(),
                     [&](const auto &child) { return HasCorrelatedSubquery(child); });
}

void QueryToOperatorTransformer::Visit(ManagedPointer<parser::JoinDefinition> node) {
  OPTIMIZER_LOG_TRACE("Transforming JoinDefinition to operators ...");

  // Get left operator
  node->GetLeftTable()->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
  auto left = std::move(output_expr_);

  // Get right operator
  node->GetRightTable()->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
  auto right = std::move(output_expr_);

  const auto type = node->GetJoinType();
  const auto condition = node->GetJoinCondition();
  std::vector<AnnotatedExpression> predicates;

  if (condition != nullptr && condition->HasSubquery()) {
    if (type == parser::JoinType::INNER) {
      // The same as a filter above the join, where a subquery can use the columns of both sides.
      SetJoin(LogicalInnerJoin::Make(arena_), std::move(left), std::move(right));
      CollectPredicates(condition, &predicates);
      Wrap(LogicalFilter::Make(arena_, std::move(predicates)));
      return;
    }

    if (HasCorrelatedSubquery(condition)) {
      // The subquery needs a row of both sides, before the join decides if they match. So for every
      // row of the left side, filter the right side.
      if (type == parser::JoinType::RIGHT) {
        std::swap(left, right); // a RIGHT JOIN b is b LEFT JOIN a
      } else if (type != parser::JoinType::LEFT) {
        throw OPTIMIZER_EXCEPTION("Correlated subqueries in ON of a full join are not supported");
      }
      output_expr_ = std::move(right);
      CollectPredicates(condition, &predicates);
      Wrap(LogicalFilter::Make(arena_, std::move(predicates)));
      SetJoin(LogicalDependentJoin::Make(arena_, DependentJoinType::LEFT, {}), std::move(left),
              std::move(output_expr_));
      return;
    }

    // The result is the same for all rows, so it can be a column of the right side.
    output_expr_ = std::move(right);
    AddSubqueryJoins(condition);
    right = std::move(output_expr_);
  }
  if (condition != nullptr) ExtractPredicates(condition, &predicates);

  auto make_join = [&]() -> Operator {
    switch (type) {
    case parser::JoinType::INNER: return LogicalInnerJoin::Make(arena_, std::move(predicates));
    case parser::JoinType::LEFT: return LogicalLeftJoin::Make(arena_, std::move(predicates));
    case parser::JoinType::RIGHT: return LogicalRightJoin::Make(arena_, std::move(predicates));
    case parser::JoinType::OUTER: return LogicalOuterJoin::Make(arena_, std::move(predicates));
    case parser::JoinType::SEMI: return LogicalSemiJoin::Make(arena_, std::move(predicates));
    default: throw std::runtime_error("Join type invalid");
    }
  };
  SetJoin(make_join(), std::move(left), std::move(right));
}

bool QueryToOperatorTransformer::RequireAggregation(ManagedPointer<parser::SelectStatement> op) {
  if (op->GetSelectGroupBy() != nullptr) { return true; }

  const auto &columns = op->GetSelectColumns();
  return std::any_of(columns.begin(), columns.end(), [&](const auto &expr) {
    return binder::GroupingChecker::ContainsAggregate(expr, op->GetDepth());
  });
}

} // namespace db7::optimizer