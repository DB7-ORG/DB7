#pragma once

#include "binder/sql_node_visitor.hpp"
#include "optimizer/operator_node.hpp"
#include "parser/expressions/abstract_expression.hpp"
#include "parser/parser_defs.hpp"
#include "shared/arena/quey_arena.hpp"

namespace db7 {
namespace catalog {
class CatalogAccessor;
}

namespace optimizer {
class AnnotatedExpression;
enum class DependentJoinType;

/** Subquery -> table alias of the join column that holds its result. */
using SubqueryAliasMap = std::unordered_map<const parser::AbstractExpression *, parser::AliasType>;

class QueryToOperatorTransformer final : public binder::SqlNodeVisitor {
private:
  QueryArena &arena_;
  ManagedPointer<catalog::CatalogAccessor> catalog_;
  ManagedPointer<parser::ParseResult> parse_result_;
  std::unique_ptr<OperatorNode> output_expr_;
  SubqueryAliasMap subquery_aliases_;

public:
  QueryToOperatorTransformer(QueryArena &arena, ManagedPointer<catalog::CatalogAccessor> catalog,
                             ManagedPointer<parser::ParseResult> parse_result);

  std::unique_ptr<OperatorNode> TakeResult() { return std::move(output_expr_); }

  /** The plan's expressions still contain their subqueries. Look up here where the result is. */
  SubqueryAliasMap TakeSubqueryAliases() { return std::move(subquery_aliases_); }

  void Visit(ManagedPointer<parser::CreateTableStatement> node) override;

  void Visit(ManagedPointer<parser::SelectStatement> node) override;

  void Visit(ManagedPointer<parser::TableRef> node) override;

  void Visit(ManagedPointer<parser::JoinDefinition> node) override;

private:
  void CollectPredicates(ManagedPointer<parser::AbstractExpression> expr,
                         std::vector<AnnotatedExpression> *predicates);

  void ExtractPredicates(ManagedPointer<parser::AbstractExpression> expr,
                         std::vector<AnnotatedExpression> *annotated_predicates);

  void GenerateTableAliasSet(const ManagedPointer<parser::AbstractExpression> expr,
                             std::unordered_set<parser::AliasType> *table_alias_set);

  void SplitPredicates(ManagedPointer<parser::AbstractExpression> expr,
                       std::vector<ManagedPointer<parser::AbstractExpression>> *predicates);

  void Wrap(Operator op);

  // Sorts and limits the current plan with one LogicalLimit. Either argument can be null.
  void AddLimit(ManagedPointer<parser::OrderByDescription> order_by,
                ManagedPointer<parser::LimitDescription> limit);

  bool HasCorrelatedSubquery(ManagedPointer<parser::AbstractExpression> expr);

  // Joins right to the current plan. condition can be null.
  void AddJoin(parser::JoinType type, ManagedPointer<parser::TableRef> right_table,
               ManagedPointer<parser::AbstractExpression> condition);

  // Whether a subquery in this part of FROM uses columns of the tables next to it (LATERAL).
  bool IsLateral(ManagedPointer<parser::TableRef> table);

  // Adds a join only for the subqueries inside aggregate functions, like sum((SELECT ...)).
  void AddJoinsInAggregates(ManagedPointer<parser::AbstractExpression> expr);

  // Adds a join for every subquery in expr.
  void AddSubqueryJoins(ManagedPointer<parser::AbstractExpression> expr);

  // For EXISTS (SELECT ...) and a scalar (SELECT ...).
  void AddSubqueryJoin(ManagedPointer<parser::SubqueryExpression> subquery, DependentJoinType type);

  // For x IN (SELECT ...).
  void AddInJoin(ManagedPointer<parser::AbstractExpression> x,
                 ManagedPointer<parser::SubqueryExpression> subquery);

  // Names the column in which the join of this subquery puts its result.
  parser::AliasType AddSubqueryAlias(ManagedPointer<parser::SubqueryExpression> subquery);

  // Joins left with the current plan, which is the one of the subquery.
  void JoinSubquery(std::unique_ptr<OperatorNode> left, DependentJoinType type, bool is_correlated,
                    const parser::AliasType &alias, std::vector<AnnotatedExpression> predicates);

  // x IN (SELECT a ...) matches where x = a, and (x, y) IN (SELECT a, b ...) where x = a and y = b.
  // rows is the table alias of the subquery's columns.
  std::vector<AnnotatedExpression> MakeInPredicates(ManagedPointer<parser::AbstractExpression> x,
                                                    ManagedPointer<parser::SelectStatement> select,
                                                    const parser::AliasType &rows);

  // Copies an expression whose subqueries already have joins. The copy uses the same joins.
  std::unique_ptr<parser::AbstractExpression>
  CopyWithSubqueries(ManagedPointer<parser::AbstractExpression> expr);

  void AddAliasesOfCopy(ManagedPointer<parser::AbstractExpression> original,
                        ManagedPointer<parser::AbstractExpression> copy);
};
} // namespace optimizer
} // namespace db7