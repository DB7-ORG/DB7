#pragma once

namespace db7::binder {

/** What an expression may be in one part of a SELECT. BindNodeVisitor::BindClause checks it. */
struct Clause {
  // Its name in "argument of {} must be type boolean". nullptr: it can have any type.
  const char *condition = nullptr;
  // Its name in "aggregate functions are not allowed in {}". nullptr: they are allowed.
  const char *no_aggregates = nullptr;
};

inline constexpr Clause kSelectList{};
inline constexpr Clause kWhere{.condition = "WHERE", .no_aggregates = "WHERE"};
inline constexpr Clause kJoinOn{.condition = "JOIN/ON", .no_aggregates = "JOIN conditions"};
inline constexpr Clause kGroupBy{.no_aggregates = "GROUP BY"};
inline constexpr Clause kHaving{.condition = "HAVING"};
inline constexpr Clause kOrderBy{};
inline constexpr Clause kLimit{.no_aggregates = "LIMIT"};
inline constexpr Clause kOffset{.no_aggregates = "OFFSET"};

} // namespace db7::binder
