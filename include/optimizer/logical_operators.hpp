#pragma once

#include "catalog/objects/create_table_info.hpp"
#include "optimizer/operator_node_contents.hpp"
#include "optimizer/optimizer_defs.hpp"
#include "parser/expressions/abstract_expression.hpp"
#include "shared/identifier.hpp"

#include <cstddef>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace db7::optimizer {

class LogicalCreateTable final : public OperatorNodeContents<LogicalCreateTable> {
public:
  static constexpr std::string_view kName = "LogicalCreateTable";
  static constexpr OperatorType kType = OperatorType::LOGICAL_CREATE_TABLE;

private:
  ManagedPointer<catalog::CreateTableInfo> create_info_;

public:
  static Operator Make(ManagedPointer<catalog::CreateTableInfo> create_info, QueryArena &arena_) {
    auto op = arena_.New<LogicalCreateTable>();
    op->create_info_ = std::move(create_info);
    return Operator(op->Cast<BaseOperatorNodeContents>());
  }

  const ManagedPointer<catalog::CreateTableInfo> GetCreateInfo() const { return create_info_; }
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
  static Operator Make(QueryArena &arena_) {
    auto get = arena_.New<LogicalGet>();
    get->table_ = "";
    get->is_for_update_ = false;
    return Operator(get->Cast<BaseOperatorNodeContents>());
  }

  static Operator Make(QueryArena &arena_, const Identifier &table,
                       std::vector<AnnotatedExpression> predicates, parser::AliasType table_alias,
                       bool is_for_update) {
    auto get = arena_.New<LogicalGet>();
    get->table_ = table;
    get->predicates_ = std::move(predicates);
    get->table_alias_ = std::move(table_alias);
    get->is_for_update_ = is_for_update;
    return Operator(get->Cast<BaseOperatorNodeContents>());
  }

  const Identifier &GetTable() const { return table_; }

  const std::vector<AnnotatedExpression> &GetPredicates() const { return predicates_; }

  const parser::AliasType &GetTableAlias() const { return table_alias_; }

  bool IsForUpdate() const { return is_for_update_; }
};

class LogicalFilter final : public OperatorNodeContents<LogicalFilter> {
public:
  static constexpr std::string_view kName = "LogicalFilter";
  static constexpr OperatorType kType = OperatorType::LOGICAL_FILTER;

private:
  std::vector<AnnotatedExpression> predicates_;

public:
  static Operator Make(QueryArena &arena_, std::vector<AnnotatedExpression> &&predicates) {
    auto op = arena_.New<LogicalFilter>();
    op->predicates_ = std::move(predicates);
    return Operator(op->Cast<BaseOperatorNodeContents>());
  }

  const std::vector<AnnotatedExpression> &GetPredicates() const { return predicates_; }
};

class LogicalProjection final : public OperatorNodeContents<LogicalProjection> {
public:
  static constexpr std::string_view kName = "LogicalProjection";
  static constexpr OperatorType kType = OperatorType::LOGICAL_PROJECTION;

private:
  std::vector<ManagedPointer<parser::AbstractExpression>> expressions_;

public:
  static Operator Make(QueryArena &arena_,
                       std::vector<ManagedPointer<parser::AbstractExpression>> &&expressions) {
    auto op = arena_.New<LogicalProjection>();
    op->expressions_ = std::move(expressions);
    return Operator(op->Cast<BaseOperatorNodeContents>());
  }

  const std::vector<ManagedPointer<parser::AbstractExpression>> &GetExpressions() const {
    return expressions_;
  }
};

/** The right side may use columns of the left side. Must be gone after unnesting. */
class LogicalDependentJoin final : public OperatorNodeContents<LogicalDependentJoin> {
public:
  static constexpr std::string_view kName = "LogicalDependentJoin";
  static constexpr OperatorType kType = OperatorType::LOGICAL_DEPENDENT_JOIN;

private:
  std::vector<AnnotatedExpression> join_predicates_;

public:
  static Operator Make(QueryArena &arena_) {
    auto join = arena_.New<LogicalDependentJoin>();
    return Operator(join->Cast<BaseOperatorNodeContents>());
  }

  static Operator Make(QueryArena &arena_, std::vector<AnnotatedExpression> &&join_predicates) {
    auto join = arena_.New<LogicalDependentJoin>();
    join->join_predicates_ = std::move(join_predicates);
    return Operator(join->Cast<BaseOperatorNodeContents>());
  }

  const std::vector<AnnotatedExpression> &GetJoinPredicates() const { return join_predicates_; }
};

/** EXISTS / IN: keeps every left row and adds a true / false / NULL column. */
class LogicalMarkJoin final : public OperatorNodeContents<LogicalMarkJoin> {
public:
  static constexpr std::string_view kName = "LogicalMarkJoin";
  static constexpr OperatorType kType = OperatorType::LOGICAL_MARK_JOIN;

private:
  std::vector<AnnotatedExpression> join_predicates_;

public:
  static Operator Make(QueryArena &arena_) {
    auto join = arena_.New<LogicalMarkJoin>();
    return Operator(join->Cast<BaseOperatorNodeContents>());
  }

  static Operator Make(QueryArena &arena_, std::vector<AnnotatedExpression> &&join_predicates) {
    auto join = arena_.New<LogicalMarkJoin>();
    join->join_predicates_ = std::move(join_predicates);
    return Operator(join->Cast<BaseOperatorNodeContents>());
  }

  const std::vector<AnnotatedExpression> &GetJoinPredicates() const { return join_predicates_; }
};

/** Scalar subquery: a left join that raises an error on more than one match. */
class LogicalSingleJoin final : public OperatorNodeContents<LogicalSingleJoin> {
public:
  static constexpr std::string_view kName = "LogicalSingleJoin";
  static constexpr OperatorType kType = OperatorType::LOGICAL_SINGLE_JOIN;

private:
  std::vector<AnnotatedExpression> join_predicates_;

public:
  static Operator Make(QueryArena &arena_) {
    auto join = arena_.New<LogicalSingleJoin>();
    return Operator(join->Cast<BaseOperatorNodeContents>());
  }

  static Operator Make(QueryArena &arena_, std::vector<AnnotatedExpression> &&join_predicates) {
    auto join = arena_.New<LogicalSingleJoin>();
    join->join_predicates_ = std::move(join_predicates);
    return Operator(join->Cast<BaseOperatorNodeContents>());
  }

  const std::vector<AnnotatedExpression> &GetJoinPredicates() const { return join_predicates_; }
};

class LogicalInnerJoin final : public OperatorNodeContents<LogicalInnerJoin> {
public:
  static constexpr std::string_view kName = "LogicalInnerJoin";
  static constexpr OperatorType kType = OperatorType::LOGICAL_INNER_JOIN;

private:
  std::vector<AnnotatedExpression> join_predicates_;

public:
  static Operator Make(QueryArena &arena_) {
    auto join = arena_.New<LogicalInnerJoin>();
    return Operator(join->Cast<BaseOperatorNodeContents>());
  }

  static Operator Make(QueryArena &arena_, std::vector<AnnotatedExpression> &&join_predicates) {
    auto join = arena_.New<LogicalInnerJoin>();
    join->join_predicates_ = std::move(join_predicates);
    return Operator(join->Cast<BaseOperatorNodeContents>());
  }

  const std::vector<AnnotatedExpression> &GetJoinPredicates() const { return join_predicates_; }
};

class LogicalLeftJoin final : public OperatorNodeContents<LogicalLeftJoin> {
public:
  static constexpr std::string_view kName = "LogicalLeftJoin";
  static constexpr OperatorType kType = OperatorType::LOGICAL_LEFT_JOIN;

private:
  std::vector<AnnotatedExpression> join_predicates_;

public:
  static Operator Make(QueryArena &arena_) {
    auto join = arena_.New<LogicalLeftJoin>();
    return Operator(join->Cast<BaseOperatorNodeContents>());
  }

  static Operator Make(QueryArena &arena_, std::vector<AnnotatedExpression> &&join_predicates) {
    auto join = arena_.New<LogicalLeftJoin>();
    join->join_predicates_ = std::move(join_predicates);
    return Operator(join->Cast<BaseOperatorNodeContents>());
  }

  const std::vector<AnnotatedExpression> &GetJoinPredicates() const { return join_predicates_; }
};

class LogicalRightJoin final : public OperatorNodeContents<LogicalRightJoin> {
public:
  static constexpr std::string_view kName = "LogicalRightJoin";
  static constexpr OperatorType kType = OperatorType::LOGICAL_RIGHT_JOIN;

private:
  std::vector<AnnotatedExpression> join_predicates_;

public:
  static Operator Make(QueryArena &arena_) {
    auto join = arena_.New<LogicalRightJoin>();
    return Operator(join->Cast<BaseOperatorNodeContents>());
  }

  static Operator Make(QueryArena &arena_, std::vector<AnnotatedExpression> &&join_predicates) {
    auto join = arena_.New<LogicalRightJoin>();
    join->join_predicates_ = std::move(join_predicates);
    return Operator(join->Cast<BaseOperatorNodeContents>());
  }

  const std::vector<AnnotatedExpression> &GetJoinPredicates() const { return join_predicates_; }
};

/** FULL OUTER JOIN: keeps unmatched rows of both sides. */
class LogicalOuterJoin final : public OperatorNodeContents<LogicalOuterJoin> {
public:
  static constexpr std::string_view kName = "LogicalOuterJoin";
  static constexpr OperatorType kType = OperatorType::LOGICAL_OUTER_JOIN;

private:
  std::vector<AnnotatedExpression> join_predicates_;

public:
  static Operator Make(QueryArena &arena_) {
    auto join = arena_.New<LogicalOuterJoin>();
    return Operator(join->Cast<BaseOperatorNodeContents>());
  }

  static Operator Make(QueryArena &arena_, std::vector<AnnotatedExpression> &&join_predicates) {
    auto join = arena_.New<LogicalOuterJoin>();
    join->join_predicates_ = std::move(join_predicates);
    return Operator(join->Cast<BaseOperatorNodeContents>());
  }

  const std::vector<AnnotatedExpression> &GetJoinPredicates() const { return join_predicates_; }
};

/** Keeps each left row that has at least one match, once. Outputs left columns only. */
class LogicalSemiJoin final : public OperatorNodeContents<LogicalSemiJoin> {
public:
  static constexpr std::string_view kName = "LogicalSemiJoin";
  static constexpr OperatorType kType = OperatorType::LOGICAL_SEMI_JOIN;

private:
  std::vector<AnnotatedExpression> join_predicates_;

public:
  static Operator Make(QueryArena &arena_) {
    auto join = arena_.New<LogicalSemiJoin>();
    return Operator(join->Cast<BaseOperatorNodeContents>());
  }

  static Operator Make(QueryArena &arena_, std::vector<AnnotatedExpression> &&join_predicates) {
    auto join = arena_.New<LogicalSemiJoin>();
    join->join_predicates_ = std::move(join_predicates);
    return Operator(join->Cast<BaseOperatorNodeContents>());
  }

  const std::vector<AnnotatedExpression> &GetJoinPredicates() const { return join_predicates_; }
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
  static Operator Make(QueryArena &arena_) {
    auto op = arena_.New<LogicalAggregateAndGroupBy>();
    return Operator(op->Cast<BaseOperatorNodeContents>());
  }

  static Operator Make(QueryArena &arena_,
                       std::vector<ManagedPointer<parser::AbstractExpression>> &&columns) {
    auto op = arena_.New<LogicalAggregateAndGroupBy>();
    op->columns_ = std::move(columns);
    return Operator(op->Cast<BaseOperatorNodeContents>());
  }

  static Operator Make(QueryArena &arena_,
                       std::vector<ManagedPointer<parser::AbstractExpression>> &&columns,
                       std::vector<AnnotatedExpression> &&having) {
    auto op = arena_.New<LogicalAggregateAndGroupBy>();
    op->columns_ = std::move(columns);
    op->having_ = std::move(having);
    return Operator(op->Cast<BaseOperatorNodeContents>());
  }

  const std::vector<ManagedPointer<parser::AbstractExpression>> &GetColumns() const {
    return columns_;
  }

  const std::vector<AnnotatedExpression> &GetHaving() const { return having_; }
};

/** LIMIT / OFFSET together with the ORDER BY that decides which rows are kept. */
class LogicalLimit final : public OperatorNodeContents<LogicalLimit> {
public:
  static constexpr std::string_view kName = "LogicalLimit";
  static constexpr OperatorType kType = OperatorType::LOGICAL_LIMIT;

private:
  size_t offset_ = 0;
  size_t limit_ = 0;
  // One direction per sort expression. Both are empty when there is no ORDER BY.
  std::vector<ManagedPointer<parser::AbstractExpression>> sort_exprs_;
  std::vector<OrderByOrderingType> sort_directions_;

public:
  static Operator Make(QueryArena &arena_, size_t offset, size_t limit,
                       std::vector<ManagedPointer<parser::AbstractExpression>> &&sort_exprs,
                       std::vector<OrderByOrderingType> &&sort_directions) {
    auto op = arena_.New<LogicalLimit>();
    op->offset_ = offset;
    op->limit_ = limit;
    op->sort_exprs_ = std::move(sort_exprs);
    op->sort_directions_ = std::move(sort_directions);
    return Operator(op->Cast<BaseOperatorNodeContents>());
  }

  size_t GetOffset() const { return offset_; }

  size_t GetLimit() const { return limit_; }

  const std::vector<ManagedPointer<parser::AbstractExpression>> &GetSortExpressions() const {
    return sort_exprs_;
  }

  const std::vector<OrderByOrderingType> &GetSortDirections() const { return sort_directions_; }
};

/** Subquery in FROM: maps each output column name to the expression that produces it. */
class LogicalQueryDerivedGet final : public OperatorNodeContents<LogicalQueryDerivedGet> {
public:
  static constexpr std::string_view kName = "LogicalQueryDerivedGet";
  static constexpr OperatorType kType = OperatorType::LOGICAL_QUERY_DERIVED_GET;

  using AliasToExprMap =
      std::unordered_map<parser::AliasType, ManagedPointer<parser::AbstractExpression>>;

private:
  parser::AliasType table_alias_;
  AliasToExprMap alias_to_expr_map_;

public:
  static Operator Make(QueryArena &arena_, parser::AliasType table_alias,
                       AliasToExprMap &&alias_to_expr_map) {
    auto get = arena_.New<LogicalQueryDerivedGet>();
    get->table_alias_ = std::move(table_alias);
    get->alias_to_expr_map_ = std::move(alias_to_expr_map);
    return Operator(get->Cast<BaseOperatorNodeContents>());
  }

  const parser::AliasType &GetTableAlias() const { return table_alias_; }

  const AliasToExprMap &GetAliasToExprMap() const { return alias_to_expr_map_; }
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
                       std::vector<ManagedPointer<parser::AbstractExpression>> &&columns) {
    auto op = arena_.New<LogicalDistinct>();
    op->columns_ = std::move(columns);
    return Operator(op->Cast<BaseOperatorNodeContents>());
  }

  const std::vector<ManagedPointer<parser::AbstractExpression>> &GetColumns() const {
    return columns_;
  }
};

static_assert(std::is_trivially_destructible_v<LogicalCreateTable>);
} // namespace db7::optimizer