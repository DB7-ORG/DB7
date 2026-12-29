#include "optimizer/logical_operators.hpp"
#include "shared/macro_helper.hpp"

#include <algorithm>
#include <array>
#include <iterator>
#include <string>
#include <unordered_set>

namespace db7::optimizer {

namespace {

using ExprPtr = ManagedPointer<parser::AbstractExpression>;
using OwnedExprs = std::vector<std::unique_ptr<parser::AbstractExpression>>;

// The FromJson helpers append every expression they create to `owned`. The nodes only hold
// ManagedPointers, so whoever receives `owned` must keep it alive as long as the node.

ExprPtr ExprFromJson(const nlohmann::json &j, OwnedExprs &owned) {
  auto deserialized = parser::DeserializeExpression(j);
  ExprPtr expr(deserialized.result_.get());
  owned.push_back(std::move(deserialized.result_));
  owned.insert(owned.end(), std::make_move_iterator(deserialized.non_owned_exprs_.begin()),
               std::make_move_iterator(deserialized.non_owned_exprs_.end()));
  return expr;
}

nlohmann::json ExprsToJson(const std::vector<ExprPtr> &exprs) {
  auto j = nlohmann::json::array();
  for (const auto &expr : exprs) { j.push_back(expr->ToJson()); }
  return j;
}

std::vector<ExprPtr> ExprsFromJson(const nlohmann::json &j, OwnedExprs &owned) {
  std::vector<ExprPtr> exprs;
  exprs.reserve(j.size());
  for (const auto &expr_json : j) { exprs.push_back(ExprFromJson(expr_json, owned)); }
  return exprs;
}

nlohmann::json PredicatesToJson(const std::vector<AnnotatedExpression> &predicates) {
  auto j = nlohmann::json::array();
  for (const auto &predicate : predicates) {
    auto aliases = nlohmann::json::array();
    for (const auto &alias : predicate.GetTableAliasSet()) { aliases.push_back(alias.ToJson()); }
    // The set is unordered. Sort so that equal nodes give equal JSON.
    std::sort(aliases.begin(), aliases.end());

    nlohmann::json predicate_json;
    predicate_json["expr"] = predicate.GetExpr()->ToJson();
    predicate_json["table_aliases"] = std::move(aliases);
    j.push_back(std::move(predicate_json));
  }
  return j;
}

std::vector<AnnotatedExpression> PredicatesFromJson(const nlohmann::json &j, OwnedExprs &owned) {
  std::vector<AnnotatedExpression> predicates;
  predicates.reserve(j.size());
  for (const auto &predicate_json : j) {
    std::unordered_set<parser::AliasType> aliases;
    for (const auto &alias_json : predicate_json.at("table_aliases")) {
      parser::AliasType alias;
      alias.FromJson(alias_json);
      aliases.insert(std::move(alias));
    }
    auto expr = ExprFromJson(predicate_json.at("expr"), owned);
    predicates.emplace_back(expr, std::move(aliases));
  }
  return predicates;
}

} // namespace

//===--------------------------------------------------------------------===//
// LogicalCreateTable
//===--------------------------------------------------------------------===//

Operator LogicalCreateTable::Make(ManagedPointer<catalog::CreateTableInfo> create_info,
                                  QueryArena &arena_) {
  auto op = arena_.New<LogicalCreateTable>();
  op->create_info_ = std::move(create_info);
  return Operator(op->Cast<BaseOperatorNodeContents>());
}

nlohmann::json LogicalCreateTable::ToJson() const {
  nlohmann::json j;
  j["type"] = kName;
  j["table"] = create_info_->table;
  return j;
}

std::vector<std::unique_ptr<parser::AbstractExpression>>
LogicalCreateTable::FromJson(const nlohmann::json &j, QueryArena &arena_) {
  DB7_UNIMPLEMENTED();
}

//===--------------------------------------------------------------------===//
// LogicalGet
//===--------------------------------------------------------------------===//

Operator LogicalGet::Make(QueryArena &arena_) {
  auto get = arena_.New<LogicalGet>();
  get->table_ = "";
  get->is_for_update_ = false;
  return Operator(get->Cast<BaseOperatorNodeContents>());
}

Operator LogicalGet::Make(QueryArena &arena_, const Identifier &table,
                          std::vector<AnnotatedExpression> predicates,
                          parser::AliasType table_alias, bool is_for_update) {
  auto get = arena_.New<LogicalGet>();
  get->table_ = table;
  get->predicates_ = std::move(predicates);
  get->table_alias_ = std::move(table_alias);
  get->is_for_update_ = is_for_update;
  return Operator(get->Cast<BaseOperatorNodeContents>());
}

nlohmann::json LogicalGet::ToJson() const {
  nlohmann::json j;
  j["type"] = kName;
  j["table"] = table_.GetIdentifierName();
  j["predicates"] = PredicatesToJson(predicates_);
  j["table_alias"] = table_alias_.ToJson();
  j["is_for_update"] = is_for_update_;
  return j;
}

std::vector<std::unique_ptr<parser::AbstractExpression>>
LogicalGet::FromJson(const nlohmann::json &j) {
  std::vector<std::unique_ptr<parser::AbstractExpression>> exprs;
  table_ = Identifier(j.at("table").get<std::string>());
  predicates_ = PredicatesFromJson(j.at("predicates"), exprs);
  table_alias_.FromJson(j.at("table_alias"));
  is_for_update_ = j.at("is_for_update").get<bool>();
  return exprs;
}

//===--------------------------------------------------------------------===//
// LogicalFilter
//===--------------------------------------------------------------------===//

Operator LogicalFilter::Make(QueryArena &arena_, std::vector<AnnotatedExpression> &&predicates) {
  auto op = arena_.New<LogicalFilter>();
  op->predicates_ = std::move(predicates);
  return Operator(op->Cast<BaseOperatorNodeContents>());
}

nlohmann::json LogicalFilter::ToJson() const {
  nlohmann::json j;
  j["type"] = kName;
  j["predicates"] = PredicatesToJson(predicates_);
  return j;
}

std::vector<std::unique_ptr<parser::AbstractExpression>>
LogicalFilter::FromJson(const nlohmann::json &j) {
  std::vector<std::unique_ptr<parser::AbstractExpression>> exprs;
  predicates_ = PredicatesFromJson(j.at("predicates"), exprs);
  return exprs;
}

//===--------------------------------------------------------------------===//
// LogicalProjection
//===--------------------------------------------------------------------===//

Operator
LogicalProjection::Make(QueryArena &arena_,
                        std::vector<ManagedPointer<parser::AbstractExpression>> &&expressions) {
  auto op = arena_.New<LogicalProjection>();
  op->expressions_ = std::move(expressions);
  return Operator(op->Cast<BaseOperatorNodeContents>());
}

nlohmann::json LogicalProjection::ToJson() const {
  nlohmann::json j;
  j["type"] = kName;
  j["expressions"] = ExprsToJson(expressions_);
  return j;
}

std::vector<std::unique_ptr<parser::AbstractExpression>>
LogicalProjection::FromJson(const nlohmann::json &j) {
  std::vector<std::unique_ptr<parser::AbstractExpression>> exprs;
  expressions_ = ExprsFromJson(j.at("expressions"), exprs);
  return exprs;
}

//===--------------------------------------------------------------------===//
// LogicalDependentJoin
//===--------------------------------------------------------------------===//

// In the order of DependentJoinType.
static constexpr std::array<std::string_view, 4> kDependentJoinNames = {"SINGLE", "MARK", "INNER",
                                                                       "LEFT"};

Operator LogicalDependentJoin::Make(QueryArena &arena_, DependentJoinType join_type,
                                    parser::AliasType output_alias,
                                    std::vector<AnnotatedExpression> &&join_predicates) {
  auto join = arena_.New<LogicalDependentJoin>();
  join->join_type_ = join_type;
  join->output_alias_ = std::move(output_alias);
  join->join_predicates_ = std::move(join_predicates);
  return Operator(join->Cast<BaseOperatorNodeContents>());
}

nlohmann::json LogicalDependentJoin::ToJson() const {
  nlohmann::json j;
  j["type"] = kName;
  j["join_type"] = kDependentJoinNames[static_cast<size_t>(join_type_)];
  j["output_alias"] = output_alias_.ToJson();
  j["join_predicates"] = PredicatesToJson(join_predicates_);
  return j;
}

std::vector<std::unique_ptr<parser::AbstractExpression>>
LogicalDependentJoin::FromJson(const nlohmann::json &j) {
  std::vector<std::unique_ptr<parser::AbstractExpression>> exprs;
  const auto name = j.at("join_type").get<std::string>();
  const auto it = std::find(kDependentJoinNames.begin(), kDependentJoinNames.end(), name);
  DB7_ASSERT(it != kDependentJoinNames.end(), "Unknown join type");
  join_type_ = static_cast<DependentJoinType>(it - kDependentJoinNames.begin());
  output_alias_.FromJson(j.at("output_alias"));
  join_predicates_ = PredicatesFromJson(j.at("join_predicates"), exprs);
  return exprs;
}

//===--------------------------------------------------------------------===//
// LogicalMarkJoin
//===--------------------------------------------------------------------===//

Operator LogicalMarkJoin::Make(QueryArena &arena_,
                               parser::AliasType output_alias,
                               std::vector<AnnotatedExpression> &&join_predicates) {
  auto join = arena_.New<LogicalMarkJoin>();
  join->output_alias_ = std::move(output_alias);
  join->join_predicates_ = std::move(join_predicates);
  return Operator(join->Cast<BaseOperatorNodeContents>());
}

nlohmann::json LogicalMarkJoin::ToJson() const {
  nlohmann::json j;
  j["type"] = kName;
  j["output_alias"] = output_alias_.ToJson();
  j["join_predicates"] = PredicatesToJson(join_predicates_);
  return j;
}

std::vector<std::unique_ptr<parser::AbstractExpression>>
LogicalMarkJoin::FromJson(const nlohmann::json &j) {
  std::vector<std::unique_ptr<parser::AbstractExpression>> exprs;
  output_alias_.FromJson(j.at("output_alias"));
  join_predicates_ = PredicatesFromJson(j.at("join_predicates"), exprs);
  return exprs;
}

//===--------------------------------------------------------------------===//
// LogicalSingleJoin
//===--------------------------------------------------------------------===//

Operator LogicalSingleJoin::Make(QueryArena &arena_,
                                 parser::AliasType output_alias,
                                 std::vector<AnnotatedExpression> &&join_predicates) {
  auto join = arena_.New<LogicalSingleJoin>();
  join->output_alias_ = std::move(output_alias);
  join->join_predicates_ = std::move(join_predicates);
  return Operator(join->Cast<BaseOperatorNodeContents>());
}

nlohmann::json LogicalSingleJoin::ToJson() const {
  nlohmann::json j;
  j["type"] = kName;
  j["output_alias"] = output_alias_.ToJson();
  j["join_predicates"] = PredicatesToJson(join_predicates_);
  return j;
}

std::vector<std::unique_ptr<parser::AbstractExpression>>
LogicalSingleJoin::FromJson(const nlohmann::json &j) {
  std::vector<std::unique_ptr<parser::AbstractExpression>> exprs;
  output_alias_.FromJson(j.at("output_alias"));
  join_predicates_ = PredicatesFromJson(j.at("join_predicates"), exprs);
  return exprs;
}

//===--------------------------------------------------------------------===//
// LogicalInnerJoin
//===--------------------------------------------------------------------===//

Operator LogicalInnerJoin::Make(QueryArena &arena_) {
  auto join = arena_.New<LogicalInnerJoin>();
  return Operator(join->Cast<BaseOperatorNodeContents>());
}

Operator LogicalInnerJoin::Make(QueryArena &arena_,
                                std::vector<AnnotatedExpression> &&join_predicates) {
  auto join = arena_.New<LogicalInnerJoin>();
  join->join_predicates_ = std::move(join_predicates);
  return Operator(join->Cast<BaseOperatorNodeContents>());
}

nlohmann::json LogicalInnerJoin::ToJson() const {
  nlohmann::json j;
  j["type"] = kName;
  j["join_predicates"] = PredicatesToJson(join_predicates_);
  return j;
}

std::vector<std::unique_ptr<parser::AbstractExpression>>
LogicalInnerJoin::FromJson(const nlohmann::json &j) {
  std::vector<std::unique_ptr<parser::AbstractExpression>> exprs;
  join_predicates_ = PredicatesFromJson(j.at("join_predicates"), exprs);
  return exprs;
}

//===--------------------------------------------------------------------===//
// LogicalLeftJoin
//===--------------------------------------------------------------------===//

Operator LogicalLeftJoin::Make(QueryArena &arena_) {
  auto join = arena_.New<LogicalLeftJoin>();
  return Operator(join->Cast<BaseOperatorNodeContents>());
}

Operator LogicalLeftJoin::Make(QueryArena &arena_,
                               std::vector<AnnotatedExpression> &&join_predicates) {
  auto join = arena_.New<LogicalLeftJoin>();
  join->join_predicates_ = std::move(join_predicates);
  return Operator(join->Cast<BaseOperatorNodeContents>());
}

nlohmann::json LogicalLeftJoin::ToJson() const {
  nlohmann::json j;
  j["type"] = kName;
  j["join_predicates"] = PredicatesToJson(join_predicates_);
  return j;
}

std::vector<std::unique_ptr<parser::AbstractExpression>>
LogicalLeftJoin::FromJson(const nlohmann::json &j) {
  std::vector<std::unique_ptr<parser::AbstractExpression>> exprs;
  join_predicates_ = PredicatesFromJson(j.at("join_predicates"), exprs);
  return exprs;
}

//===--------------------------------------------------------------------===//
// LogicalRightJoin
//===--------------------------------------------------------------------===//

Operator LogicalRightJoin::Make(QueryArena &arena_) {
  auto join = arena_.New<LogicalRightJoin>();
  return Operator(join->Cast<BaseOperatorNodeContents>());
}

Operator LogicalRightJoin::Make(QueryArena &arena_,
                                std::vector<AnnotatedExpression> &&join_predicates) {
  auto join = arena_.New<LogicalRightJoin>();
  join->join_predicates_ = std::move(join_predicates);
  return Operator(join->Cast<BaseOperatorNodeContents>());
}

nlohmann::json LogicalRightJoin::ToJson() const {
  nlohmann::json j;
  j["type"] = kName;
  j["join_predicates"] = PredicatesToJson(join_predicates_);
  return j;
}

std::vector<std::unique_ptr<parser::AbstractExpression>>
LogicalRightJoin::FromJson(const nlohmann::json &j) {
  std::vector<std::unique_ptr<parser::AbstractExpression>> exprs;
  join_predicates_ = PredicatesFromJson(j.at("join_predicates"), exprs);
  return exprs;
}

//===--------------------------------------------------------------------===//
// LogicalOuterJoin
//===--------------------------------------------------------------------===//

Operator LogicalOuterJoin::Make(QueryArena &arena_) {
  auto join = arena_.New<LogicalOuterJoin>();
  return Operator(join->Cast<BaseOperatorNodeContents>());
}

Operator LogicalOuterJoin::Make(QueryArena &arena_,
                                std::vector<AnnotatedExpression> &&join_predicates) {
  auto join = arena_.New<LogicalOuterJoin>();
  join->join_predicates_ = std::move(join_predicates);
  return Operator(join->Cast<BaseOperatorNodeContents>());
}

nlohmann::json LogicalOuterJoin::ToJson() const {
  nlohmann::json j;
  j["type"] = kName;
  j["join_predicates"] = PredicatesToJson(join_predicates_);
  return j;
}

std::vector<std::unique_ptr<parser::AbstractExpression>>
LogicalOuterJoin::FromJson(const nlohmann::json &j) {
  std::vector<std::unique_ptr<parser::AbstractExpression>> exprs;
  join_predicates_ = PredicatesFromJson(j.at("join_predicates"), exprs);
  return exprs;
}

//===--------------------------------------------------------------------===//
// LogicalSemiJoin
//===--------------------------------------------------------------------===//

Operator LogicalSemiJoin::Make(QueryArena &arena_) {
  auto join = arena_.New<LogicalSemiJoin>();
  return Operator(join->Cast<BaseOperatorNodeContents>());
}

Operator LogicalSemiJoin::Make(QueryArena &arena_,
                               std::vector<AnnotatedExpression> &&join_predicates) {
  auto join = arena_.New<LogicalSemiJoin>();
  join->join_predicates_ = std::move(join_predicates);
  return Operator(join->Cast<BaseOperatorNodeContents>());
}

nlohmann::json LogicalSemiJoin::ToJson() const {
  nlohmann::json j;
  j["type"] = kName;
  j["join_predicates"] = PredicatesToJson(join_predicates_);
  return j;
}

std::vector<std::unique_ptr<parser::AbstractExpression>>
LogicalSemiJoin::FromJson(const nlohmann::json &j) {
  std::vector<std::unique_ptr<parser::AbstractExpression>> exprs;
  join_predicates_ = PredicatesFromJson(j.at("join_predicates"), exprs);
  return exprs;
}

//===--------------------------------------------------------------------===//
// LogicalAggregateAndGroupBy
//===--------------------------------------------------------------------===//

Operator LogicalAggregateAndGroupBy::Make(QueryArena &arena_) {
  auto op = arena_.New<LogicalAggregateAndGroupBy>();
  return Operator(op->Cast<BaseOperatorNodeContents>());
}

Operator LogicalAggregateAndGroupBy::Make(
    QueryArena &arena_, std::vector<ManagedPointer<parser::AbstractExpression>> &&columns) {
  auto op = arena_.New<LogicalAggregateAndGroupBy>();
  op->columns_ = std::move(columns);
  return Operator(op->Cast<BaseOperatorNodeContents>());
}

Operator
LogicalAggregateAndGroupBy::Make(QueryArena &arena_,
                                 std::vector<ManagedPointer<parser::AbstractExpression>> &&columns,
                                 std::vector<AnnotatedExpression> &&having) {
  auto op = arena_.New<LogicalAggregateAndGroupBy>();
  op->columns_ = std::move(columns);
  op->having_ = std::move(having);
  return Operator(op->Cast<BaseOperatorNodeContents>());
}

nlohmann::json LogicalAggregateAndGroupBy::ToJson() const {
  nlohmann::json j;
  j["type"] = kName;
  j["columns"] = ExprsToJson(columns_);
  j["having"] = PredicatesToJson(having_);
  return j;
}

std::vector<std::unique_ptr<parser::AbstractExpression>>
LogicalAggregateAndGroupBy::FromJson(const nlohmann::json &j) {
  std::vector<std::unique_ptr<parser::AbstractExpression>> exprs;
  columns_ = ExprsFromJson(j.at("columns"), exprs);
  having_ = PredicatesFromJson(j.at("having"), exprs);
  return exprs;
}

//===--------------------------------------------------------------------===//
// LogicalLimit
//===--------------------------------------------------------------------===//

Operator LogicalLimit::Make(QueryArena &arena_, ManagedPointer<parser::AbstractExpression> offset,
                            ManagedPointer<parser::AbstractExpression> limit,
                            std::vector<ManagedPointer<parser::AbstractExpression>> &&sort_exprs,
                            std::vector<OrderByOrderingType> &&sort_directions) {
  auto op = arena_.New<LogicalLimit>();
  op->offset_ = offset;
  op->limit_ = limit;
  op->sort_exprs_ = std::move(sort_exprs);
  op->sort_directions_ = std::move(sort_directions);
  return Operator(op->Cast<BaseOperatorNodeContents>());
}

nlohmann::json LogicalLimit::ToJson() const {
  nlohmann::json j;
  j["type"] = kName;
  j["offset"] = offset_ == nullptr ? nlohmann::json(nullptr) : offset_->ToJson();
  j["limit"] = limit_ == nullptr ? nlohmann::json(nullptr) : limit_->ToJson();
  j["sort_exprs"] = ExprsToJson(sort_exprs_);
  j["sort_directions"] = sort_directions_;
  return j;
}

std::vector<std::unique_ptr<parser::AbstractExpression>>
LogicalLimit::FromJson(const nlohmann::json &j) {
  std::vector<std::unique_ptr<parser::AbstractExpression>> exprs;
  if (!j.at("offset").is_null()) offset_ = ExprFromJson(j.at("offset"), exprs);
  if (!j.at("limit").is_null()) limit_ = ExprFromJson(j.at("limit"), exprs);
  sort_exprs_ = ExprsFromJson(j.at("sort_exprs"), exprs);
  sort_directions_ = j.at("sort_directions").get<std::vector<OrderByOrderingType>>();
  return exprs;
}

//===--------------------------------------------------------------------===//
// LogicalQueryDerivedGet
//===--------------------------------------------------------------------===//

Operator
LogicalQueryDerivedGet::Make(QueryArena &arena_, parser::AliasType table_alias,
                             std::vector<ManagedPointer<parser::AbstractExpression>> &&columns) {
  auto get = arena_.New<LogicalQueryDerivedGet>();
  get->table_alias_ = std::move(table_alias);
  get->columns_ = std::move(columns);
  return Operator(get->Cast<BaseOperatorNodeContents>());
}

nlohmann::json LogicalQueryDerivedGet::ToJson() const {
  nlohmann::json j;
  j["type"] = kName;
  j["table_alias"] = table_alias_.ToJson();
  j["columns"] = ExprsToJson(columns_);
  return j;
}

std::vector<std::unique_ptr<parser::AbstractExpression>>
LogicalQueryDerivedGet::FromJson(const nlohmann::json &j) {
  std::vector<std::unique_ptr<parser::AbstractExpression>> exprs;
  table_alias_.FromJson(j.at("table_alias"));
  columns_ = ExprsFromJson(j.at("columns"), exprs);
  return exprs;
}

//===--------------------------------------------------------------------===//
// LogicalDistinct
//===--------------------------------------------------------------------===//

Operator LogicalDistinct::Make(QueryArena &arena_,
                               std::vector<ManagedPointer<parser::AbstractExpression>> &&columns) {
  auto op = arena_.New<LogicalDistinct>();
  op->columns_ = std::move(columns);
  return Operator(op->Cast<BaseOperatorNodeContents>());
}

nlohmann::json LogicalDistinct::ToJson() const {
  nlohmann::json j;
  j["type"] = kName;
  j["columns"] = ExprsToJson(columns_);
  return j;
}

std::vector<std::unique_ptr<parser::AbstractExpression>>
LogicalDistinct::FromJson(const nlohmann::json &j) {
  std::vector<std::unique_ptr<parser::AbstractExpression>> exprs;
  columns_ = ExprsFromJson(j.at("columns"), exprs);
  return exprs;
}

} // namespace db7::optimizer