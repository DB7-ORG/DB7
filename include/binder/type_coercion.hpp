#pragma once

#include "parser/expressions/abstract_expression.hpp"
#include "shared/managed_pointer.hpp"
#include "shared/types/sql_type_defs.hpp"

#include <memory>
#include <optional>
#include <vector>

namespace db7::parser {
class SubqueryExpression;
}

namespace db7::binder {
class BinderSherpa;

/**
 * All type rules between expressions: which type operands have in common, and how to get them
 * there. Works on expressions that are already bound, and knows nothing about tables or clauses.
 *
 * Giving operands one type takes two steps:
 *   1. CommonType picks the type. It changes nothing.
 *   2. Coerce converts one operand to it.
 */
class TypeCoercion {
public:
  using Expr = ManagedPointer<parser::AbstractExpression>;

  TypeCoercion() = delete;

  /**
   * @return the one type that fits all operands, or nullopt if every operand is NULL. Throws if no
   * type fits.
   */
  static std::optional<SqlType> CommonType(const std::vector<Expr> &operands);

  /**
   * Converts an operand to the target type. Constants and parameters are converted in place,
   * anything else is wrapped in a cast.
   * @param operand the pointer that the parent expression owns it with
   */
  static void Coerce(std::unique_ptr<parser::AbstractExpression> &operand, const SqlType &target,
                     BinderSherpa &sherpa);

  /**
   * Checks that a bound expression can be used as a condition, and makes NULL, 'true' and a text $1
   * boolean.
   * @param where name of the place, for the error message
   */
  static void CoerceToBoolean(Expr expr, const char *where, BinderSherpa &sherpa);

  /** For operands that are all NULL: the result is text, like SELECT NULL. */
  static void NullsToText(const std::vector<Expr> &operands);

  /** Checks x IN (SELECT ...) and gives NULL, '5' and $1 in x the type of their column. */
  static void CoerceInSubquery(Expr lhs, ManagedPointer<parser::SubqueryExpression> subquery,
                               BinderSherpa &sherpa);
};

} // namespace db7::binder
