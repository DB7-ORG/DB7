// Runs a logical plan directly, one operator at a time, on tables that live in memory.
//
// Only for tests: it is slow on purpose. It does exactly what the plan says and nothing more, so a
// wrong result means a wrong plan. In particular:
//   - Only a dependent join shows the columns of its left side to its right side. If any other join
//     needs that, the column isn't found and you get a PlanError.
//   - A subquery inside an expression is never run. Its result is read from the column that the
//     subquery's join added, found through the SubqueryAliasMap.
//
// Errors:
//   ExecutionError    the query itself fails, Postgres gives an error too (e.g. division by zero)
//   PlanError         the plan is broken
//   UnsupportedError  the interpreter can't do this yet

#pragma once

#include "optimizer/logical_operators.hpp"
#include "optimizer/operator_node.hpp"
#include "optimizer/query_to_operator_transformer.hpp"
#include "parser/expressions/aggregate_expression.hpp"
#include "parser/expressions/case_expression.hpp"
#include "parser/expressions/column_value_expression.hpp"
#include "parser/expressions/constant_value_expression.hpp"
#include "parser/expressions/subquery_expression.hpp"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <compare>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

namespace db7::test {

struct ExecutionError : std::runtime_error {
  using std::runtime_error::runtime_error;
};
struct PlanError : std::runtime_error {
  using std::runtime_error::runtime_error;
};
struct UnsupportedError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

// =========================================================================
// VALUES
// =========================================================================

/** A value that could not be computed. Reading it throws. Like in Postgres, the query only fails if
 *  something uses the value: SELECT 1 FROM (SELECT 1 / 0) d is fine. */
struct Failure {
  std::string message;
  auto operator<=>(const Failure &) const = default;
};

/** monostate is NULL. Decimals are doubles: close enough to test plans. */
using Value = std::variant<std::monostate, bool, i64, double, std::string, Failure>;

inline const Value kNull{};

inline bool IsNull(const Value &v) { return std::holds_alternative<std::monostate>(v); }

inline bool IsNumber(const Value &v) {
  return std::holds_alternative<i64>(v) || std::holds_alternative<double>(v);
}

inline double ToDouble(const Value &v) {
  if (const auto *i = std::get_if<i64>(&v)) return static_cast<double>(*i);
  if (const auto *d = std::get_if<double>(&v)) return *d;
  throw PlanError("expected a number");
}

/** < 0, 0 or > 0. Neither side may be NULL. */
inline int Compare(const Value &a, const Value &b) {
  if (IsNumber(a) && IsNumber(b)) {
    if (a.index() == b.index() && std::holds_alternative<i64>(a)) {
      const i64 x = std::get<i64>(a), y = std::get<i64>(b);
      return x < y ? -1 : x > y;
    }
    const double x = ToDouble(a), y = ToDouble(b);
    // 0.1 + 0.2 = 0.3 must hold, as it does for real decimals
    if (std::abs(x - y) <= 1e-12 * std::max({1.0, std::abs(x), std::abs(y)})) return 0;
    return x < y ? -1 : 1;
  }
  if (a.index() != b.index()) throw PlanError("comparing values of different types");
  return a < b ? -1 : b < a;
}

/** The text that Postgres's COPY prints: t / f, \N for NULL, and escaped strings. */
inline std::string ToText(const Value &v) {
  if (IsNull(v)) return "\\N";
  if (const auto *b = std::get_if<bool>(&v)) return *b ? "t" : "f";
  if (const auto *i = std::get_if<i64>(&v)) return std::to_string(*i);
  if (const auto *d = std::get_if<double>(&v)) {
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%.10g", *d == 0 ? 0.0 : *d); // no -0
    return buffer;
  }
  std::string text;
  for (const char c : std::get<std::string>(v)) {
    switch (c) {
    case '\\': text += "\\\\"; break;
    case '\n': text += "\\n"; break;
    case '\t': text += "\\t"; break;
    case '\r': text += "\\r"; break;
    default: text += c;
    }
  }
  return text;
}

// =========================================================================
// ROWS
// =========================================================================

/** Columns are found by oid, not by name: a subquery in FROM can have columns without a name, or
 *  several with the same one. The oids are those the binder gives. */
struct ColumnId {
  parser::AliasType table;
  catalog::col_oid_t oid;
};
using Schema = std::vector<ColumnId>;

/** The only column that a mark or single join adds. */
inline constexpr catalog::col_oid_t kSubqueryResult = 0;

/** Rows of a base table, for LogicalGet. */
struct Table {
  std::vector<std::string> columns;
  std::vector<std::vector<Value>> rows;
};
using Tables = std::map<std::string, Table>;

struct Row {
  Schema columns;
  std::vector<Value> values; // one per column
  /** What the projection computed. Its input columns stay visible, because the plan refers to a
   *  value by the expression that made it, not by its position. */
  std::vector<Value> output;
  /** After an aggregate: the rows of the group. The plan keeps count(x) inside the expressions
   *  above the aggregate, so that is where it gets computed. */
  std::shared_ptr<const std::vector<Row>> group;

  void Add(const parser::AliasType &table, catalog::col_oid_t oid, Value value) {
    columns.push_back({table, oid});
    values.push_back(std::move(value));
  }

  const Value *Find(const parser::AliasType &table, catalog::col_oid_t oid) const {
    for (size_t i = 0; i < columns.size(); i++) {
      if (columns[i].oid == oid && columns[i].table == table) return &values[i];
    }
    return nullptr;
  }
};

/** The row an expression runs on, and the rows of the queries around it. */
struct Scope {
  const Row *row;
  const Scope *outer;
};

// =========================================================================
// INTERPRETER
// =========================================================================

class PlanInterpreter {
private:
  using Expr = ManagedPointer<parser::AbstractExpression>;
  using Node = ManagedPointer<optimizer::AbstractOptimizerNode>;
  using Type = parser::ExpressionType;
  using Rows = std::vector<Row>;

  const Tables &tables_;
  const optimizer::SubqueryAliasMap &subquery_aliases_;

public:
  PlanInterpreter(const Tables &tables, const optimizer::SubqueryAliasMap &subquery_aliases)
      : tables_(tables), subquery_aliases_(subquery_aliases) {}

  /** The rows the plan returns. The root must be a projection. */
  std::vector<std::vector<Value>> Run(Node plan) {
    if (plan->Contents()->GetOpType() != optimizer::OperatorType::LOGICAL_PROJECTION) {
      throw PlanError("the root of the plan is not a projection");
    }
    std::vector<std::vector<Value>> result;
    for (auto &row : Execute(plan, nullptr)) {
      for (const auto &value : row.output) Read(value);
      result.push_back(std::move(row.output));
    }
    return result;
  }

private:
  template <typename T>
  static ManagedPointer<T> As(Node node) {
    return node->Contents()->GetContentsAs<T>();
  }

  // -----------------------------------------------------------------------
  // Operators
  // -----------------------------------------------------------------------

  /** @param outer rows of the queries around this one, nullptr if none may be used */
  Rows Execute(Node node, const Scope *outer) {
    using Op = optimizer::OperatorType;
    const auto children = node->GetChildren();
    switch (node->Contents()->GetOpType()) {
    case Op::LOGICAL_GET: return Get(*As<optimizer::LogicalGet>(node), outer);

    case Op::LOGICAL_FILTER:
      return Filter(Execute(children[0], outer),
                    As<optimizer::LogicalFilter>(node)->GetPredicates(), outer);

    case Op::LOGICAL_PROJECTION: {
      auto rows = Execute(children[0], outer);
      for (auto &row : rows) {
        const Scope scope{&row, outer};
        std::vector<Value> output;
        for (const auto &expr : As<optimizer::LogicalProjection>(node)->GetExpressions()) {
          output.push_back(TryEval(expr, scope));
        }
        row.output = std::move(output);
      }
      return rows;
    }

    case Op::LOGICAL_AGGREGATE_AND_GROUP_BY:
      return Aggregate(*As<optimizer::LogicalAggregateAndGroupBy>(node), children[0], outer);

    case Op::LOGICAL_DISTINCT: {
      Rows result;
      std::set<std::vector<std::string>> seen;
      for (auto &row : Execute(children[0], outer)) {
        const auto key = Key(As<optimizer::LogicalDistinct>(node)->GetColumns(), {&row, outer});
        if (seen.insert(key).second) result.push_back(std::move(row));
      }
      return result;
    }

    case Op::LOGICAL_LIMIT:
      return Limit(*As<optimizer::LogicalLimit>(node), Execute(children[0], outer), outer);

    case Op::LOGICAL_QUERY_DERIVED_GET: {
      const auto get = As<optimizer::LogicalQueryDerivedGet>(node);
      Rows result;
      for (const auto &row : Execute(children[0], outer)) {
        Row derived;
        for (size_t i = 0; i < get->GetColumns().size(); i++) {
          derived.Add(get->GetTableAlias(), DerivedColumn(i),
                      TryEval(get->GetColumns()[i], {&row, outer}));
        }
        result.push_back(std::move(derived));
      }
      return result;
    }

    case Op::LOGICAL_INNER_JOIN:
      return Join(node, As<optimizer::LogicalInnerJoin>(node)->GetJoinPredicates(), outer);
    case Op::LOGICAL_LEFT_JOIN:
      return Join(node, As<optimizer::LogicalLeftJoin>(node)->GetJoinPredicates(), outer);
    case Op::LOGICAL_RIGHT_JOIN:
      return Join(node, As<optimizer::LogicalRightJoin>(node)->GetJoinPredicates(), outer);
    case Op::LOGICAL_OUTER_JOIN:
      return Join(node, As<optimizer::LogicalOuterJoin>(node)->GetJoinPredicates(), outer);
    case Op::LOGICAL_SEMI_JOIN:
      return Join(node, As<optimizer::LogicalSemiJoin>(node)->GetJoinPredicates(), outer);

    case Op::LOGICAL_MARK_JOIN: {
      const auto join = As<optimizer::LogicalMarkJoin>(node);
      return SubqueryJoin(children, optimizer::DependentJoinType::MARK, false,
                          join->GetOutputAlias(), join->GetJoinPredicates(), outer);
    }
    case Op::LOGICAL_SINGLE_JOIN: {
      const auto join = As<optimizer::LogicalSingleJoin>(node);
      return SubqueryJoin(children, optimizer::DependentJoinType::SINGLE, false,
                          join->GetOutputAlias(), join->GetJoinPredicates(), outer);
    }
    case Op::LOGICAL_DEPENDENT_JOIN: {
      const auto join = As<optimizer::LogicalDependentJoin>(node);
      if (!AddsColumn(join->GetJoinType())) {
        return DependentJoin(children, join->GetJoinType(), join->GetJoinPredicates(), outer);
      }
      return SubqueryJoin(children, join->GetJoinType(), true, join->GetOutputAlias(),
                          join->GetJoinPredicates(), outer);
    }

    default: throw UnsupportedError("operator " + node->Contents()->GetName());
    }
  }

  /** The columns a plan returns, also when it returns no rows. */
  Schema GetSchema(Node node) {
    using Op = optimizer::OperatorType;
    const auto children = node->GetChildren();
    Schema schema;
    switch (node->Contents()->GetOpType()) {
    case Op::LOGICAL_GET: {
      const auto get = As<optimizer::LogicalGet>(node);
      if (get->GetTable().empty()) return {};
      for (size_t i = 0; i < FindTable(get->GetTable()).columns.size(); i++) {
        schema.push_back({get->GetTableAlias(), static_cast<catalog::col_oid_t>(i)});
      }
      return schema;
    }
    case Op::LOGICAL_QUERY_DERIVED_GET: {
      const auto get = As<optimizer::LogicalQueryDerivedGet>(node);
      for (size_t i = 0; i < get->GetColumns().size(); i++) {
        schema.push_back({get->GetTableAlias(), DerivedColumn(i)});
      }
      return schema;
    }
    case Op::LOGICAL_DEPENDENT_JOIN:
      if (AddsColumn(As<optimizer::LogicalDependentJoin>(node)->GetJoinType())) {
        return GetSchema(children[0]);
      }
      [[fallthrough]];
    case Op::LOGICAL_INNER_JOIN:
    case Op::LOGICAL_LEFT_JOIN:
    case Op::LOGICAL_RIGHT_JOIN:
    case Op::LOGICAL_OUTER_JOIN: {
      schema = GetSchema(children[0]);
      for (auto &column : GetSchema(children[1])) schema.push_back(std::move(column));
      return schema;
    }
    default: return GetSchema(children[0]); // the rest only passes on the columns of its left input
    }
  }

  static catalog::col_oid_t DerivedColumn(size_t position) {
    return catalog::MakeTempOid(static_cast<catalog::col_oid_t>(position));
  }

  const Table &FindTable(const Identifier &name) const {
    for (const auto &[table_name, table] : tables_) {
      if (name == table_name) return table;
    }
    throw UnsupportedError("no data for table " + name.GetIdentifierName());
  }

  Rows Get(const optimizer::LogicalGet &get, const Scope *outer) {
    if (get.GetTable().empty()) return {Row{}}; // SELECT without FROM: one row, no columns
    const Table &table = FindTable(get.GetTable());
    Rows rows;
    for (const auto &values : table.rows) {
      Row row;
      for (size_t i = 0; i < values.size(); i++) {
        row.Add(get.GetTableAlias(), static_cast<catalog::col_oid_t>(i), values[i]);
      }
      rows.push_back(std::move(row));
    }
    return Filter(std::move(rows), get.GetPredicates(), outer);
  }

  Rows Filter(Rows rows, const std::vector<optimizer::AnnotatedExpression> &predicates,
              const Scope *outer) {
    Rows result;
    for (auto &row : rows) {
      if (Matches(predicates, {&row, outer}) == Value(true)) result.push_back(std::move(row));
    }
    return result;
  }

  Rows Aggregate(const optimizer::LogicalAggregateAndGroupBy &aggregate, Node child,
                 const Scope *outer) {
    std::vector<std::shared_ptr<Rows>> groups;
    std::map<std::vector<std::string>, size_t> group_of_key;
    const auto &columns = aggregate.GetColumns();
    if (columns.empty()) groups.push_back(std::make_shared<Rows>()); // one group, also if empty

    for (auto &row : Execute(child, outer)) {
      size_t group = 0;
      if (!columns.empty()) {
        const auto [it, is_new] = group_of_key.emplace(Key(columns, {&row, outer}), groups.size());
        if (is_new) groups.push_back(std::make_shared<Rows>());
        group = it->second;
      }
      groups[group]->push_back(std::move(row));
    }

    Rows result;
    for (const auto &group : groups) {
      // All rows of a group agree on the grouped columns, so any row can stand for the group.
      Row row = group->empty() ? NullRow(GetSchema(child)) : group->front();
      row.group = group;
      result.push_back(std::move(row));
    }
    return Filter(std::move(result), aggregate.GetHaving(), outer);
  }

  /** Sorts, then skips OFFSET rows and keeps LIMIT rows. */
  Rows Limit(const optimizer::LogicalLimit &limit, Rows rows, const Scope *outer) {
    if (rows.empty()) return rows;
    rows = Sort(limit, std::move(rows), outer);

    // Both are the same for every row, so any row can be used. NULL counts as not given.
    const auto row_count = [&](Expr expr, i64 not_given) {
      const Value value = expr == nullptr ? kNull : Eval(expr, {&rows[0], outer});
      if (IsNull(value)) return not_given;
      if (std::get<i64>(value) < 0) throw ExecutionError("LIMIT and OFFSET must not be negative");
      return std::get<i64>(value);
    };
    const i64 size = static_cast<i64>(rows.size());
    const i64 begin = std::min(row_count(limit.GetOffset(), 0), size);
    const i64 count = std::min(row_count(limit.GetLimit(), size), size - begin);
    return Rows(rows.begin() + begin, rows.begin() + begin + count);
  }

  Rows Sort(const optimizer::LogicalLimit &limit, Rows rows, const Scope *outer) {
    const auto &exprs = limit.GetSortExpressions();
    if (exprs.empty()) return rows;

    std::vector<std::pair<std::vector<Value>, Row>> keyed;
    for (auto &row : rows) {
      std::vector<Value> key;
      for (const auto &expr : exprs) key.push_back(Eval(expr, {&row, outer}));
      keyed.emplace_back(std::move(key), std::move(row));
    }
    std::stable_sort(keyed.begin(), keyed.end(), [&](const auto &a, const auto &b) {
      for (size_t i = 0; i < exprs.size(); i++) {
        const Value &x = a.first[i], &y = b.first[i];
        const int order = IsNull(x) || IsNull(y) ? IsNull(x) - IsNull(y) : Compare(x, y);
        if (order == 0) continue;
        const bool is_asc = limit.GetSortDirections()[i] == optimizer::OrderByOrderingType::ASC;
        return is_asc == (order < 0);
      }
      return false;
    });

    Rows result;
    for (auto &[key, row] : keyed) result.push_back(std::move(row));
    return result;
  }

  /** Inner, left, right, full outer and semi join. */
  Rows Join(Node node, const std::vector<optimizer::AnnotatedExpression> &predicates,
            const Scope *outer) {
    using Op = optimizer::OperatorType;
    const Op type = node->Contents()->GetOpType();
    const auto children = node->GetChildren();
    const Rows left = Execute(children[0], outer);
    const Rows right = Execute(children[1], outer);

    Rows result;
    std::vector<bool> right_matched(right.size(), false);
    for (const auto &l : left) {
      bool matched = false;
      for (size_t i = 0; i < right.size(); i++) {
        Row joined = Concat(l, right[i]);
        if (Matches(predicates, {&joined, outer}) != Value(true)) continue;
        matched = right_matched[i] = true;
        if (type == Op::LOGICAL_SEMI_JOIN) break;
        result.push_back(std::move(joined));
      }
      if (type == Op::LOGICAL_SEMI_JOIN) {
        if (matched) result.push_back(l);
      } else if (!matched && (type == Op::LOGICAL_LEFT_JOIN || type == Op::LOGICAL_OUTER_JOIN)) {
        result.push_back(Concat(l, NullRow(GetSchema(children[1]))));
      }
    }
    if (type == Op::LOGICAL_RIGHT_JOIN || type == Op::LOGICAL_OUTER_JOIN) {
      const Row nulls = NullRow(GetSchema(children[0]));
      for (size_t i = 0; i < right.size(); i++) {
        if (!right_matched[i]) result.push_back(Concat(nulls, right[i]));
      }
    }
    return result;
  }

  /** Mark and single joins add the result of a subquery, the others return the columns of both
   *  sides. */
  static bool AddsColumn(optimizer::DependentJoinType type) {
    return type == optimizer::DependentJoinType::MARK ||
           type == optimizer::DependentJoinType::SINGLE;
  }

  /** An inner or left join that runs its right side again for every left row. */
  Rows DependentJoin(const std::vector<Node> &children, optimizer::DependentJoinType type,
                     const std::vector<optimizer::AnnotatedExpression> &predicates,
                     const Scope *outer) {
    Rows result;
    for (const auto &l : Execute(children[0], outer)) {
      const Scope scope{&l, outer};
      bool matched = false;
      for (const auto &r : Execute(children[1], &scope)) {
        Row joined = Concat(l, r);
        if (Matches(predicates, {&joined, outer}) != Value(true)) continue;
        matched = true;
        result.push_back(std::move(joined));
      }
      if (!matched && type == optimizer::DependentJoinType::LEFT) {
        result.push_back(Concat(l, NullRow(GetSchema(children[1]))));
      }
    }
    return result;
  }

  /** Mark, single and dependent join: each left row once, plus the result of the subquery. */
  Rows SubqueryJoin(const std::vector<Node> &children, optimizer::DependentJoinType type,
                    bool is_dependent, const parser::AliasType &alias,
                    const std::vector<optimizer::AnnotatedExpression> &predicates,
                    const Scope *outer) {
    Rows result = Execute(children[0], outer);
    Rows right;
    if (!is_dependent) right = Execute(children[1], outer); // once: it can't see the left side

    for (auto &l : result) {
      if (is_dependent) {
        const Scope scope{&l, outer};
        right = Execute(children[1], &scope);
      }

      Value mark = false;
      Value value = kNull;
      bool matched = false;
      for (const auto &r : right) {
        const Row joined = Concat(l, r);
        const Value matches = Matches(predicates, {&joined, outer});
        if (matches == Value(false)) continue;
        if (IsNull(matches)) {
          if (mark == Value(false)) mark = kNull; // x IN (..., NULL): unknown, unless one matches
          continue;
        }
        mark = true;
        if (type == optimizer::DependentJoinType::MARK) break;
        if (matched) {
          value = Failure{"more than one row returned by a subquery used as an expression"};
          break;
        }
        matched = true;
        if (r.output.size() != 1) {
          throw PlanError("the right side of a single join must return one column");
        }
        value = r.output[0];
      }

      if (type == optimizer::DependentJoinType::MARK) {
        l.Add(alias, kSubqueryResult, mark);
      } else {
        l.Add(alias, kSubqueryResult, value);
      }
    }
    return result;
  }

  static Row Concat(const Row &left, const Row &right) {
    Row row = left;
    row.columns.insert(row.columns.end(), right.columns.begin(), right.columns.end());
    row.values.insert(row.values.end(), right.values.begin(), right.values.end());
    return row;
  }

  static Row NullRow(Schema schema) {
    Row row;
    row.values.resize(schema.size());
    row.columns = std::move(schema);
    return row;
  }

  /** For grouping and DISTINCT, where NULL equals NULL. */
  std::vector<std::string> Key(const std::vector<Expr> &exprs, const Scope &scope) {
    std::vector<std::string> key;
    for (const auto &expr : exprs) key.push_back(ToText(Eval(expr, scope)));
    return key;
  }

  // -----------------------------------------------------------------------
  // Expressions
  // -----------------------------------------------------------------------

  /** AND of all predicates: true, false or NULL. */
  Value Matches(const std::vector<optimizer::AnnotatedExpression> &predicates, const Scope &scope) {
    Value result = true;
    for (const auto &predicate : predicates) {
      const Value value = Eval(predicate.GetExpr(), scope);
      if (value == Value(false)) return false;
      if (IsNull(value)) result = kNull;
    }
    return result;
  }

  static const Value &Read(const Value &value) {
    if (const auto *failure = std::get_if<Failure>(&value)) throw ExecutionError(failure->message);
    return value;
  }

  /** For values that may never be used: an error becomes a Failure. */
  Value TryEval(Expr expr, const Scope &scope) {
    try {
      return Eval(expr, scope);
    } catch (const ExecutionError &e) { return Failure{e.what()}; }
  }

  static const Value *FindColumn(const parser::AliasType &table, catalog::col_oid_t oid,
                                 const Scope &scope) {
    for (const Scope *s = &scope; s != nullptr; s = s->outer) {
      if (const Value *value = s->row->Find(table, oid)) return &Read(*value);
    }
    return nullptr;
  }

  /** The SELECT of x IN (SELECT ...), and not one in a list: x IN ((SELECT ...), 5). */
  static bool IsInSubquery(Expr expr) {
    return expr->GetExpressionType() == Type::ROW_SUBQUERY &&
           expr.CastManagedPointerTo<parser::SubqueryExpression>()->GetKind() ==
               parser::SubqueryKind::In;
  }

  Value SubqueryResult(Expr subquery, const Scope &scope) {
    const auto it = subquery_aliases_.find(subquery.Get());
    if (it == subquery_aliases_.end()) throw PlanError("a subquery has no join");
    const Value *value = FindColumn(it->second, kSubqueryResult, scope);
    if (value != nullptr) return *value;
    throw PlanError("the join of " + it->second.GetName().GetIdentifierName() +
                    " is not below this point in the plan");
  }

  Value Eval(Expr expr, const Scope &scope) {
    const Type type = expr->GetExpressionType();
    const auto arg = [&](size_t i) { return Eval(expr->GetChild(i), scope); };

    switch (type) {
    case Type::VALUE_CONSTANT: return Constant(expr);
    case Type::COLUMN_VALUE: {
      const auto column = expr.CastManagedPointerTo<parser::ColumnValueExpression>();
      const Value *value = FindColumn(column->GetTableAlias(), column->GetColumnOid(), scope);
      if (value != nullptr) return *value;
      const Identifier &name = column->GetColumnName();
      throw PlanError("no column " + column->GetTableAlias().GetName().GetIdentifierName() + "." +
                      (name.empty() ? "(unnamed)" : name.GetIdentifierName()) +
                      " at this point in the plan");
    }
    case Type::ROW_SUBQUERY: return SubqueryResult(expr, scope);
    case Type::OPERATOR_EXISTS: return SubqueryResult(expr->GetChild(0), scope);

    case Type::CONJUNCTION_AND:
    case Type::CONJUNCTION_OR: {
      const Value decides = type == Type::CONJUNCTION_OR; // this value settles the result
      Value result = type == Type::CONJUNCTION_AND;
      for (size_t i = 0; i < expr->GetChildrenSize(); i++) {
        const Value value = arg(i);
        if (value == decides) return decides;
        if (IsNull(value)) result = kNull;
      }
      return result;
    }
    case Type::OPERATOR_NOT: {
      const Value value = arg(0);
      return IsNull(value) ? kNull : Value(!std::get<bool>(value));
    }

    case Type::OPERATOR_IS_NULL: return IsNull(arg(0));
    case Type::OPERATOR_IS_NOT_NULL: return !IsNull(arg(0));
    case Type::COMPARE_IS_DISTINCT_FROM: {
      const Value a = arg(0), b = arg(1);
      return IsNull(a) || IsNull(b) ? IsNull(a) != IsNull(b) : Compare(a, b) != 0;
    }
    case Type::OPERATOR_COALESCE:
      for (size_t i = 0; i < expr->GetChildrenSize(); i++) {
        if (Value value = arg(i); !IsNull(value)) return value;
      }
      return kNull;
    case Type::OPERATOR_NULL_IF: {
      const Value a = arg(0), b = arg(1);
      return !IsNull(a) && !IsNull(b) && Compare(a, b) == 0 ? kNull : a;
    }
    case Type::OPERATOR_CASE_EXPR: {
      const auto c = expr.CastManagedPointerTo<parser::CaseExpression>();
      for (size_t i = 0; i < c->GetWhenClauseSize(); i++) {
        if (Eval(c->GetWhenClauseCondition(i), scope) == Value(true)) {
          return Eval(c->GetWhenClauseResult(i), scope);
        }
      }
      return c->GetDefaultClause() == nullptr ? kNull : Eval(c->GetDefaultClause(), scope);
    }
    case Type::OPERATOR_CAST:
      return Cast(arg(0), expr->GetChild(0)->GetReturnValueType(), expr->GetReturnValueType());

    case Type::COMPARE_IN: {
      if (IsInSubquery(expr->GetChild(1))) return SubqueryResult(expr->GetChild(1), scope);
      const Value value = arg(0);
      Value result = false;
      for (size_t i = 1; i < expr->GetChildrenSize(); i++) {
        const Value item = arg(i);
        if (IsNull(value) || IsNull(item)) {
          result = kNull;
        } else if (Compare(value, item) == 0) {
          return true;
        }
      }
      return result;
    }

    case Type::AGGREGATE_COUNT:
    case Type::AGGREGATE_SUM:
    case Type::AGGREGATE_MIN:
    case Type::AGGREGATE_MAX:
    case Type::AGGREGATE_AVG: return AggregateValue(expr, scope);

    case Type::OPERATOR_UNARY_MINUS: {
      const Value value = arg(0);
      if (IsNull(value)) return kNull;
      if (const auto *i = std::get_if<i64>(&value)) {
        return CheckRange(-static_cast<i128>(*i), expr->GetReturnValueType());
      }
      return -ToDouble(value);
    }
    default: break;
    }

    // The rest takes two operands, and is NULL if one of them is.
    if (expr->GetChildrenSize() != 2) throw Unsupported(type);
    // Like Postgres, an operand that fails doesn't matter if the other one is NULL.
    const Value a = TryEval(expr->GetChild(0), scope), b = TryEval(expr->GetChild(1), scope);
    if (IsNull(a) || IsNull(b)) return kNull;
    Read(a);
    Read(b);
    switch (type) {
    case Type::COMPARE_EQUAL: return Compare(a, b) == 0;
    case Type::COMPARE_NOT_EQUAL: return Compare(a, b) != 0;
    case Type::COMPARE_LESS_THAN: return Compare(a, b) < 0;
    case Type::COMPARE_GREATER_THAN: return Compare(a, b) > 0;
    case Type::COMPARE_LESS_THAN_OR_EQUAL_TO: return Compare(a, b) <= 0;
    case Type::COMPARE_GREATER_THAN_OR_EQUAL_TO: return Compare(a, b) >= 0;
    case Type::COMPARE_LIKE: return Like(Text(a).c_str(), Text(b).c_str());
    case Type::COMPARE_NOT_LIKE: return !Like(Text(a).c_str(), Text(b).c_str());
    case Type::OPERATOR_CONCAT: return Text(a) + Text(b);
    case Type::OPERATOR_PLUS:
    case Type::OPERATOR_MINUS:
    case Type::OPERATOR_MULTIPLY:
    case Type::OPERATOR_DIVIDE:
    case Type::OPERATOR_MOD: return Arithmetic(type, a, b, expr->GetReturnValueType());
    default: throw Unsupported(type);
    }
  }

  static UnsupportedError Unsupported(Type type) {
    return UnsupportedError("expression type " + std::to_string(static_cast<int>(type)));
  }

  static const std::string &Text(const Value &v) {
    if (const auto *text = std::get_if<std::string>(&v)) return *text;
    throw PlanError("expected text");
  }

  static Value Constant(Expr expr) {
    const auto constant = expr.CastManagedPointerTo<parser::ConstantValueExpression>();
    if (constant->IsNull()) return kNull;
    const SqlType type = constant->GetReturnValueType();
    switch (type.id) {
    case SqlTypeId::Boolean: return constant->GetBoolVal().val_;
    case SqlTypeId::TinyInt:
    case SqlTypeId::SmallInt:
    case SqlTypeId::Integer:
    case SqlTypeId::BigInt: return static_cast<i64>(constant->GetInteger().val_);
    case SqlTypeId::Double: return constant->GetReal().val_;
    case SqlTypeId::Decimal: {
      const auto scaled = static_cast<i64>(constant->GetDecimalVal().val_);
      return static_cast<double>(scaled) / std::pow(10.0, type.scale);
    }
    case SqlTypeId::Varchar: return std::string(constant->GetStringVal().StringView());
    default: throw UnsupportedError("constant of type " + SqlTypeName(type));
    }
  }

  static Value CheckRange(i128 value, const SqlType &type) {
    int bits = 63;
    if (type.id == SqlTypeId::TinyInt) bits = 7;
    if (type.id == SqlTypeId::SmallInt) bits = 15;
    if (type.id == SqlTypeId::Integer) bits = 31;
    const i128 limit = static_cast<i128>(1) << bits;
    if (value < -limit || value >= limit) throw ExecutionError("integer out of range");
    return static_cast<i64>(value);
  }

  static Value Arithmetic(Type op, const Value &a, const Value &b, const SqlType &type) {
    const bool divides = op == Type::OPERATOR_DIVIDE || op == Type::OPERATOR_MOD;
    if (divides && ToDouble(b) == 0) throw ExecutionError("division by zero");

    if (std::holds_alternative<i64>(a) && std::holds_alternative<i64>(b)) {
      const i128 x = std::get<i64>(a), y = std::get<i64>(b);
      switch (op) {
      case Type::OPERATOR_PLUS: return CheckRange(x + y, type);
      case Type::OPERATOR_MINUS: return CheckRange(x - y, type);
      case Type::OPERATOR_MULTIPLY: return CheckRange(x * y, type);
      case Type::OPERATOR_DIVIDE: return CheckRange(x / y, type); // drops the fraction
      default: return CheckRange(x % y, type);
      }
    }
    const double x = ToDouble(a), y = ToDouble(b);
    switch (op) {
    case Type::OPERATOR_PLUS: return x + y;
    case Type::OPERATOR_MINUS: return x - y;
    case Type::OPERATOR_MULTIPLY: return x * y;
    case Type::OPERATOR_DIVIDE: return x / y;
    default: return std::fmod(x, y);
    }
  }

  static Value Cast(const Value &value, const SqlType &from, const SqlType &to) {
    if (IsNull(value)) return kNull;
    const auto *text = std::get_if<std::string>(&value);
    const auto *boolean = std::get_if<bool>(&value);

    if (to.id == SqlTypeId::Varchar) {
      if (text != nullptr) return *text;
      if (boolean != nullptr) return std::string(*boolean ? "true" : "false");
      if (from.id == SqlTypeId::Decimal) {
        char buffer[64];
        std::snprintf(buffer, sizeof(buffer), "%.*f", from.scale, ToDouble(value));
        return std::string(buffer);
      }
      return ToText(value);
    }
    if (to.id == SqlTypeId::Boolean) {
      if (boolean != nullptr) return *boolean;
      if (text == nullptr) return ToDouble(value) != 0;
      std::string lower = Trim(*text);
      for (char &c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      static const std::set<std::string> kTrue{"t",  "tr",  "tru", "true", "y",
                                               "ye", "yes", "on",  "1"};
      static const std::set<std::string> kFalse{"f", "fa", "fal", "fals", "false",
                                                "n", "no", "of",  "off",  "0"};
      if (kTrue.count(lower) > 0) return true;
      if (kFalse.count(lower) > 0) return false;
      throw ExecutionError("invalid input syntax for type boolean: \"" + *text + "\"");
    }

    if (!IsNumeric(to.id)) throw UnsupportedError("cast to " + SqlTypeName(to));
    if (IsIntegral(to.id)) {
      if (boolean != nullptr) return static_cast<i64>(*boolean);
      if (const auto *i = std::get_if<i64>(&value)) return CheckRange(*i, to);
      if (text != nullptr) {
        const std::string trimmed = Trim(*text);
        char *end = nullptr;
        errno = 0;
        const long long parsed = std::strtoll(trimmed.c_str(), &end, 10);
        if (trimmed.empty() || *end != '\0') {
          throw ExecutionError("invalid input syntax for type integer: \"" + *text + "\"");
        }
        if (errno == ERANGE) throw ExecutionError("integer out of range");
        return CheckRange(parsed, to);
      }
      // Decimals round halves away from zero, doubles to the even neighbor.
      const double d = ToDouble(value);
      const double rounded = from.id == SqlTypeId::Double ? std::nearbyint(d) : std::round(d);
      if (std::abs(rounded) >= 9.3e18) throw ExecutionError("integer out of range");
      return CheckRange(static_cast<i128>(rounded), to);
    }

    // to Double or Decimal
    double d;
    if (text != nullptr) {
      const std::string trimmed = Trim(*text);
      char *end = nullptr;
      d = std::strtod(trimmed.c_str(), &end);
      if (trimmed.empty() || *end != '\0') {
        throw ExecutionError("invalid input syntax for type numeric: \"" + *text + "\"");
      }
    } else {
      d = ToDouble(value);
    }
    if (to.id == SqlTypeId::Double) return d;
    const double scale = std::pow(10.0, to.scale);
    d = std::round(d * scale) / scale;
    if (std::abs(d) >= std::pow(10.0, to.precision - to.scale)) {
      throw ExecutionError("numeric field overflow");
    }
    return d;
  }

  static std::string Trim(const std::string &text) {
    const auto begin = text.find_first_not_of(" \t\r\n");
    if (begin == std::string::npos) return "";
    return text.substr(begin, text.find_last_not_of(" \t\r\n") - begin + 1);
  }

  static bool Like(const char *text, const char *pattern) {
    for (; *pattern != '\0'; pattern++) {
      if (*pattern == '%') {
        for (const char *rest = text;; rest++) {
          if (Like(rest, pattern + 1)) return true;
          if (*rest == '\0') return false;
        }
      }
      if (*text == '\0') return false;
      if (*pattern == '_') { // one character, not one byte
        text++;
        while ((*text & 0xC0) == 0x80) text++;
        continue;
      }
      if (*pattern == '\\' && *++pattern == '\0') {
        throw ExecutionError("LIKE pattern must not end with escape character");
      }
      if (*text++ != *pattern) return false;
    }
    return *text == '\0';
  }

  // -----------------------------------------------------------------------
  // Aggregate functions
  // -----------------------------------------------------------------------

  static void CollectColumns(Expr expr, std::vector<Expr> *columns) {
    if (expr->GetExpressionType() == Type::COLUMN_VALUE) columns->push_back(expr);
    for (const auto &child : expr->GetChildren()) CollectColumns(child, columns);
  }

  /** An aggregate belongs to the innermost query that owns one of its columns. sum(u.age) in a
   *  subquery is a sum of the outer query, if u is a table of the outer query. */
  const Scope &AggregateScope(Expr expr, const Scope &scope) {
    std::vector<Expr> columns;
    CollectColumns(expr, &columns);
    for (const Scope *s = &scope; s != nullptr; s = s->outer) {
      const bool owns = std::any_of(columns.begin(), columns.end(), [&](Expr c) {
        const auto column = c.CastManagedPointerTo<parser::ColumnValueExpression>();
        return s->row->Find(column->GetTableAlias(), column->GetColumnOid()) != nullptr;
      });
      if (!owns && !columns.empty()) continue;
      if (s->row->group == nullptr) {
        throw PlanError("aggregate function without an aggregate below");
      }
      return *s;
    }
    throw PlanError("no input for an aggregate function at this point in the plan");
  }

  Value AggregateValue(Expr expr, const Scope &scope) {
    const Type type = expr->GetExpressionType();
    const Scope &owner = AggregateScope(expr, scope);
    const bool is_star =
        expr->GetChildrenSize() == 0 || expr->GetChild(0)->GetExpressionType() == Type::STAR;

    i64 count = 0;
    Value sum = kNull, best = kNull;
    std::set<std::string> seen;
    for (const auto &row : *owner.row->group) {
      if (is_star) {
        count++;
        continue;
      }
      const Value value = Eval(expr->GetChild(0), {&row, owner.outer});
      if (IsNull(value)) continue;
      if (expr.CastManagedPointerTo<parser::AggregateExpression>()->IsDistinct() &&
          !seen.insert(ToText(value)).second) {
        continue;
      }
      count++;
      if (type == Type::AGGREGATE_MIN || type == Type::AGGREGATE_MAX) {
        const int order = IsNull(best) ? 0 : Compare(value, best);
        if (IsNull(best) || (type == Type::AGGREGATE_MIN ? order < 0 : order > 0)) best = value;
      } else if (type != Type::AGGREGATE_COUNT) {
        sum = IsNull(sum) ? value
                          : Arithmetic(Type::OPERATOR_PLUS, sum, value, SqlType(SqlTypeId::BigInt));
      }
    }

    switch (type) {
    case Type::AGGREGATE_COUNT: return count;
    case Type::AGGREGATE_SUM: return sum;
    case Type::AGGREGATE_AVG: return count == 0 ? kNull : Value(ToDouble(sum) / count);
    default: return best;
    }
  }
};

// =========================================================================
// PRINTING
// =========================================================================

/** The plan as a tree of operator names, for error messages. */
inline std::string PlanToString(ManagedPointer<optimizer::AbstractOptimizerNode> node,
                                size_t depth = 0) {
  const auto contents = node->Contents();
  std::string line(depth * 2, ' ');
  line += contents->GetName();
  if (const auto get = contents->GetContentsAs<optimizer::LogicalGet>(); get != nullptr) {
    line += " " + (get->GetTable().empty() ? "(no table)" : get->GetTable().GetIdentifierName()) +
            " " + get->GetTableAlias().GetName().GetIdentifierName();
  }
  const auto add_alias = [&](const parser::AliasType &alias) {
    line += " adds " + alias.GetName().GetIdentifierName();
  };
  if (const auto join = contents->GetContentsAs<optimizer::LogicalDependentJoin>();
      join != nullptr) {
    switch (join->GetJoinType()) {
    case optimizer::DependentJoinType::SINGLE: line += " [SINGLE]"; break;
    case optimizer::DependentJoinType::MARK: line += " [MARK]"; break;
    case optimizer::DependentJoinType::INNER: line += " [INNER]"; break;
    case optimizer::DependentJoinType::LEFT: line += " [LEFT]"; break;
    }
    if (!join->GetOutputAlias().Empty()) add_alias(join->GetOutputAlias());
  }
  if (const auto join = contents->GetContentsAs<optimizer::LogicalMarkJoin>(); join != nullptr) {
    add_alias(join->GetOutputAlias());
  }
  if (const auto join = contents->GetContentsAs<optimizer::LogicalSingleJoin>(); join != nullptr) {
    add_alias(join->GetOutputAlias());
  }
  line += "\n";
  for (const auto &child : node->GetChildren()) line += PlanToString(child, depth + 1);
  return line;
}

} // namespace db7::test
