#pragma once

#include "binder/sql_node_visitor.hpp"
#include "optimizer/operator_node.hpp"
#include "parser/expressions/abstract_expression.hpp"
#include "shared/arena/quey_arena.hpp"

namespace db7 {
namespace catalog {
class CatalogAccessor;
}

namespace optimizer {
class AnnotatedExpression;
enum class DependentJoinType;

class QueryToOperatorTransformer final : public binder::SqlNodeVisitor {
private:
  QueryArena &arena_;
  ManagedPointer<catalog::CatalogAccessor> catalog_;
  ManagedPointer<parser::ParseResult> parse_result_;
  std::unique_ptr<OperatorNode> output_expr_;

public:
  QueryToOperatorTransformer(QueryArena &arena, ManagedPointer<catalog::CatalogAccessor> catalog,
                             ManagedPointer<parser::ParseResult> parse_result);

  std::unique_ptr<OperatorNode> TakeResult() { return std::move(output_expr_); }

  void Visit(ManagedPointer<parser::CreateTableStatement> node) override;

  void Visit(ManagedPointer<parser::SelectStatement> node) override;

  void Visit(ManagedPointer<parser::TableRef> node) override;

  void Visit(ManagedPointer<parser::JoinDefinition> node) override;

private:
  std::unordered_map<parser::AliasType, ManagedPointer<parser::AbstractExpression>>
  ConstructSelectElementMap(
      const std::vector<ManagedPointer<parser::AbstractExpression>> &select_list);

  void CollectPredicates(ManagedPointer<parser::AbstractExpression> expr,
                         std::vector<AnnotatedExpression> *predicates);

  void ExtractPredicates(ManagedPointer<parser::AbstractExpression> expr,
                         std::vector<AnnotatedExpression> *annotated_predicates);

  void GenerateTableAliasSet(const ManagedPointer<parser::AbstractExpression> expr,
                             std::unordered_set<parser::AliasType> *table_alias_set);

  void SplitPredicates(ManagedPointer<parser::AbstractExpression> expr,
                       std::vector<ManagedPointer<parser::AbstractExpression>> *predicates);

  bool RequireAggregation(ManagedPointer<parser::SelectStatement> op);

  void Wrap(Operator op);

  void AddSubqueryJoins(ManagedPointer<parser::AbstractExpression> expr);

  void AddSubqueryJoin(ManagedPointer<parser::SubqueryExpression> subquery, DependentJoinType type);
};
} // namespace optimizer
} // namespace db7