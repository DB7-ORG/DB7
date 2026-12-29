#pragma once

#include "catalog/objects/create_table_info.hpp"
#include "optimizer/operator_node_contents.hpp"
#include "optimizer/optimizer_defs.hpp"
#include "parser/expressions/abstract_expression.hpp"
#include "shared/identifier.hpp"

#include "third_party/json.hpp"

#include <cstddef>
#include <memory>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace db7::optimizer {

// JSON: ToJson() writes the node's own fields plus "type" (its kName), not its children.
// FromJson() fills a node made with arena.New<T>() and returns the expressions it created. The
// node only points to them, so the caller must keep them alive as long as the node.

class LogicalCreateTable final : public OperatorNodeContents<LogicalCreateTable> {
public:
  static constexpr std::string_view kName = "LogicalCreateTable";
  static constexpr OperatorType kType = OperatorType::LOGICAL_CREATE_TABLE;

private:
  ManagedPointer<catalog::CreateTableInfo> create_info_;

public:
  static Operator Make(ManagedPointer<catalog::CreateTableInfo> create_info, QueryArena &arena_);

  const ManagedPointer<catalog::CreateTableInfo> GetCreateInfo() const { return create_info_; }

  nlohmann::json ToJson() const override;

  /** Takes the arena because the new CreateTableInfo needs an owner. */
  std::vector<std::unique_ptr<parser::AbstractExpression>> FromJson(const nlohmann::json &j,
                                                                    QueryArena &arena_);
};

class LogicalGet final : public OperatorNodeContents<LogicalGet> {
public:
  static constexpr std::string_view kName = "LogicalGet";
  static constexpr OperatorType kType = OperatorType::LOGICAL_GET;

private:
  Identifier table_;
  std::vector<AnnotatedExpression> predicates_;
  parser::AliasType table_alias_;
  bool is_for_update_ = false;

public:
  /** SELECT without FROM: no table. */
  static Operator Make(QueryArena &arena_);

  static Operator Make(QueryArena &arena_, const Identifier &table,
                       std::vector<AnnotatedExpression> predicates, parser::AliasType table_alias,
                       bool is_for_update);

  const Identifier &GetTable() const { return table_; }

  const std::vector<AnnotatedExpression> &GetPredicates() const { return predicates_; }

  const parser::AliasType &GetTableAlias() const { return table_alias_; }

  bool IsForUpdate() const { return is_for_update_; }

  nlohmann::json ToJson() const override;

  std::vector<std::unique_ptr<parser::AbstractExpression>> FromJson(const nlohmann::json &j);
};

class LogicalFilter final : public OperatorNodeContents<LogicalFilter> {
public:
  static constexpr std::string_view kName = "LogicalFilter";
  static constexpr OperatorType kType = OperatorType::LOGICAL_FILTER;

private:
  std::vector<AnnotatedExpression> predicates_;

public:
  static Operator Make(QueryArena &arena_, std::vector<AnnotatedExpression> &&predicates);

  const std::vector<AnnotatedExpression> &GetPredicates() const { return predicates_; }

  nlohmann::json ToJson() const override;

  std::vector<std::unique_ptr<parser::AbstractExpression>> FromJson(const nlohmann::json &j);
};

class LogicalProjection final : public OperatorNodeContents<LogicalProjection> {
public:
  static constexpr std::string_view kName = "LogicalProjection";
  static constexpr OperatorType kType = OperatorType::LOGICAL_PROJECTION;

private:
  std::vector<ManagedPointer<parser::AbstractExpression>> expressions_;

public:
  static Operator Make(QueryArena &arena_,
                       std::vector<ManagedPointer<parser::AbstractExpression>> &&expressions);

  const std::vector<ManagedPointer<parser::AbstractExpression>> &GetExpressions() const {
    return expressions_;
  }

  nlohmann::json ToJson() const override;

  std::vector<std::unique_ptr<parser::AbstractExpression>> FromJson(const nlohmann::json &j);
};

/** The join that a dependent join turns into after unnesting. INNER and LEFT add no column. */
enum class DependentJoinType { SINGLE, MARK, INNER, LEFT };

/** The right side may use columns of the left side. Must be gone after unnesting. */
class LogicalDependentJoin final : public OperatorNodeContents<LogicalDependentJoin> {
public:
  static constexpr std::string_view kName = "LogicalDependentJoin";
  static constexpr OperatorType kType = OperatorType::LOGICAL_DEPENDENT_JOIN;

private:
  DependentJoinType join_type_ = DependentJoinType::SINGLE;
  parser::AliasType output_alias_;
  std::vector<AnnotatedExpression> join_predicates_;

public:
  static Operator Make(QueryArena &arena_, DependentJoinType join_type,
                       parser::AliasType output_alias,
                       std::vector<AnnotatedExpression> &&join_predicates = {});

  DependentJoinType GetJoinType() const { return join_type_; }

  /** Table alias of the column this join adds to the rows of the left side. */
  const parser::AliasType &GetOutputAlias() const { return output_alias_; }

  const std::vector<AnnotatedExpression> &GetJoinPredicates() const { return join_predicates_; }

  nlohmann::json ToJson() const override;

  std::vector<std::unique_ptr<parser::AbstractExpression>> FromJson(const nlohmann::json &j);
};

/** EXISTS / IN: keeps every left row and adds a true / false / NULL column. */
class LogicalMarkJoin final : public OperatorNodeContents<LogicalMarkJoin> {
public:
  static constexpr std::string_view kName = "LogicalMarkJoin";
  static constexpr OperatorType kType = OperatorType::LOGICAL_MARK_JOIN;

private:
  parser::AliasType output_alias_;
  std::vector<AnnotatedExpression> join_predicates_;

public:
  static Operator Make(QueryArena &arena_, parser::AliasType output_alias,
                       std::vector<AnnotatedExpression> &&join_predicates = {});

  /** Table alias of the column this join adds to the rows of the left side. */
  const parser::AliasType &GetOutputAlias() const { return output_alias_; }

  const std::vector<AnnotatedExpression> &GetJoinPredicates() const { return join_predicates_; }

  nlohmann::json ToJson() const override;

  std::vector<std::unique_ptr<parser::AbstractExpression>> FromJson(const nlohmann::json &j);
};

/** Scalar subquery: a left join that raises an error on more than one match. */
class LogicalSingleJoin final : public OperatorNodeContents<LogicalSingleJoin> {
public:
  static constexpr std::string_view kName = "LogicalSingleJoin";
  static constexpr OperatorType kType = OperatorType::LOGICAL_SINGLE_JOIN;

private:
  parser::AliasType output_alias_;
  std::vector<AnnotatedExpression> join_predicates_;

public:
  static Operator Make(QueryArena &arena_, parser::AliasType output_alias,
                       std::vector<AnnotatedExpression> &&join_predicates = {});

  /** Table alias of the column this join adds to the rows of the left side. */
  const parser::AliasType &GetOutputAlias() const { return output_alias_; }

  const std::vector<AnnotatedExpression> &GetJoinPredicates() const { return join_predicates_; }

  nlohmann::json ToJson() const override;

  std::vector<std::unique_ptr<parser::AbstractExpression>> FromJson(const nlohmann::json &j);
};

class LogicalInnerJoin final : public OperatorNodeContents<LogicalInnerJoin> {
public:
  static constexpr std::string_view kName = "LogicalInnerJoin";
  static constexpr OperatorType kType = OperatorType::LOGICAL_INNER_JOIN;

private:
  std::vector<AnnotatedExpression> join_predicates_;

public:
  static Operator Make(QueryArena &arena_);

  static Operator Make(QueryArena &arena_, std::vector<AnnotatedExpression> &&join_predicates);

  const std::vector<AnnotatedExpression> &GetJoinPredicates() const { return join_predicates_; }

  nlohmann::json ToJson() const override;

  std::vector<std::unique_ptr<parser::AbstractExpression>> FromJson(const nlohmann::json &j);
};

class LogicalLeftJoin final : public OperatorNodeContents<LogicalLeftJoin> {
public:
  static constexpr std::string_view kName = "LogicalLeftJoin";
  static constexpr OperatorType kType = OperatorType::LOGICAL_LEFT_JOIN;

private:
  std::vector<AnnotatedExpression> join_predicates_;

public:
  static Operator Make(QueryArena &arena_);

  static Operator Make(QueryArena &arena_, std::vector<AnnotatedExpression> &&join_predicates);

  const std::vector<AnnotatedExpression> &GetJoinPredicates() const { return join_predicates_; }

  nlohmann::json ToJson() const override;

  std::vector<std::unique_ptr<parser::AbstractExpression>> FromJson(const nlohmann::json &j);
};

class LogicalRightJoin final : public OperatorNodeContents<LogicalRightJoin> {
public:
  static constexpr std::string_view kName = "LogicalRightJoin";
  static constexpr OperatorType kType = OperatorType::LOGICAL_RIGHT_JOIN;

private:
  std::vector<AnnotatedExpression> join_predicates_;

public:
  static Operator Make(QueryArena &arena_);

  static Operator Make(QueryArena &arena_, std::vector<AnnotatedExpression> &&join_predicates);

  const std::vector<AnnotatedExpression> &GetJoinPredicates() const { return join_predicates_; }

  nlohmann::json ToJson() const override;

  std::vector<std::unique_ptr<parser::AbstractExpression>> FromJson(const nlohmann::json &j);
};

/** FULL OUTER JOIN: keeps unmatched rows of both sides. */
class LogicalOuterJoin final : public OperatorNodeContents<LogicalOuterJoin> {
public:
  static constexpr std::string_view kName = "LogicalOuterJoin";
  static constexpr OperatorType kType = OperatorType::LOGICAL_OUTER_JOIN;

private:
  std::vector<AnnotatedExpression> join_predicates_;

public:
  static Operator Make(QueryArena &arena_);

  static Operator Make(QueryArena &arena_, std::vector<AnnotatedExpression> &&join_predicates);

  const std::vector<AnnotatedExpression> &GetJoinPredicates() const { return join_predicates_; }

  nlohmann::json ToJson() const override;

  std::vector<std::unique_ptr<parser::AbstractExpression>> FromJson(const nlohmann::json &j);
};

/** Keeps each left row that has at least one match, once. Outputs left columns only. */
class LogicalSemiJoin final : public OperatorNodeContents<LogicalSemiJoin> {
public:
  static constexpr std::string_view kName = "LogicalSemiJoin";
  static constexpr OperatorType kType = OperatorType::LOGICAL_SEMI_JOIN;

private:
  std::vector<AnnotatedExpression> join_predicates_;

public:
  static Operator Make(QueryArena &arena_);

  static Operator Make(QueryArena &arena_, std::vector<AnnotatedExpression> &&join_predicates);

  const std::vector<AnnotatedExpression> &GetJoinPredicates() const { return join_predicates_; }

  nlohmann::json ToJson() const override;

  std::vector<std::unique_ptr<parser::AbstractExpression>> FromJson(const nlohmann::json &j);
};

class LogicalAggregateAndGroupBy final : public OperatorNodeContents<LogicalAggregateAndGroupBy> {
public:
  static constexpr std::string_view kName = "LogicalAggregateAndGroupBy";
  static constexpr OperatorType kType = OperatorType::LOGICAL_AGGREGATE_AND_GROUP_BY;

private:
  std::vector<ManagedPointer<parser::AbstractExpression>> columns_;
  std::vector<AnnotatedExpression> having_;

public:
  /** Aggregate without GROUP BY: always returns exactly one row, even on empty input. */
  static Operator Make(QueryArena &arena_);

  static Operator Make(QueryArena &arena_,
                       std::vector<ManagedPointer<parser::AbstractExpression>> &&columns);

  static Operator Make(QueryArena &arena_,
                       std::vector<ManagedPointer<parser::AbstractExpression>> &&columns,
                       std::vector<AnnotatedExpression> &&having);

  const std::vector<ManagedPointer<parser::AbstractExpression>> &GetColumns() const {
    return columns_;
  }

  const std::vector<AnnotatedExpression> &GetHaving() const { return having_; }

  nlohmann::json ToJson() const override;

  std::vector<std::unique_ptr<parser::AbstractExpression>> FromJson(const nlohmann::json &j);
};

/** LIMIT / OFFSET together with the ORDER BY that decides which rows are kept. */
class LogicalLimit final : public OperatorNodeContents<LogicalLimit> {
public:
  static constexpr std::string_view kName = "LogicalLimit";
  static constexpr OperatorType kType = OperatorType::LOGICAL_LIMIT;

private:
  // nullptr = no OFFSET / no LIMIT. The value is the same for every row. NULL counts as not given,
  // a negative number is an error.
  ManagedPointer<parser::AbstractExpression> offset_;
  ManagedPointer<parser::AbstractExpression> limit_;
  // One direction per sort expression. Both are empty when there is no ORDER BY. NULL is larger
  // than every other value: last in ASC, first in DESC.
  std::vector<ManagedPointer<parser::AbstractExpression>> sort_exprs_;
  std::vector<OrderByOrderingType> sort_directions_;

public:
  static Operator Make(QueryArena &arena_, ManagedPointer<parser::AbstractExpression> offset,
                       ManagedPointer<parser::AbstractExpression> limit,
                       std::vector<ManagedPointer<parser::AbstractExpression>> &&sort_exprs,
                       std::vector<OrderByOrderingType> &&sort_directions);

  ManagedPointer<parser::AbstractExpression> GetOffset() const { return offset_; }

  ManagedPointer<parser::AbstractExpression> GetLimit() const { return limit_; }

  const std::vector<ManagedPointer<parser::AbstractExpression>> &GetSortExpressions() const {
    return sort_exprs_;
  }

  const std::vector<OrderByOrderingType> &GetSortDirections() const { return sort_directions_; }

  nlohmann::json ToJson() const override;

  std::vector<std::unique_ptr<parser::AbstractExpression>> FromJson(const nlohmann::json &j);
};

/** Subquery in FROM. Its columns go by position: they can have no name, or the same one. */
class LogicalQueryDerivedGet final : public OperatorNodeContents<LogicalQueryDerivedGet> {
public:
  static constexpr std::string_view kName = "LogicalQueryDerivedGet";
  static constexpr OperatorType kType = OperatorType::LOGICAL_QUERY_DERIVED_GET;

private:
  parser::AliasType table_alias_;
  // Column i has the column oid MakeTempOid(i), as the binder gave it.
  std::vector<ManagedPointer<parser::AbstractExpression>> columns_;

public:
  static Operator Make(QueryArena &arena_, parser::AliasType table_alias,
                       std::vector<ManagedPointer<parser::AbstractExpression>> &&columns);

  const parser::AliasType &GetTableAlias() const { return table_alias_; }

  const std::vector<ManagedPointer<parser::AbstractExpression>> &GetColumns() const {
    return columns_;
  }

  nlohmann::json ToJson() const override;

  std::vector<std::unique_ptr<parser::AbstractExpression>> FromJson(const nlohmann::json &j);
};

/** Removes duplicate rows. Never computes aggregates, only uses values from its child. */
class LogicalDistinct final : public OperatorNodeContents<LogicalDistinct> {
public:
  static constexpr std::string_view kName = "LogicalDistinct";
  static constexpr OperatorType kType = OperatorType::LOGICAL_DISTINCT;

private:
  std::vector<ManagedPointer<parser::AbstractExpression>> columns_;

public:
  static Operator Make(QueryArena &arena_,
                       std::vector<ManagedPointer<parser::AbstractExpression>> &&columns);

  const std::vector<ManagedPointer<parser::AbstractExpression>> &GetColumns() const {
    return columns_;
  }

  nlohmann::json ToJson() const override;

  std::vector<std::unique_ptr<parser::AbstractExpression>> FromJson(const nlohmann::json &j);
};

static_assert(std::is_trivially_destructible_v<LogicalCreateTable>);
} // namespace db7::optimizer