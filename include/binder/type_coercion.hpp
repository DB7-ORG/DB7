#pragma once

#include "parser/expressions/abstract_expression.hpp"
#include "shared/managed_pointer.hpp"
#include "shared/types/sql_type_defs.hpp"

#include <memory>
#include <span>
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
   * @return the one type that fits all operands. Operands of type Unknown don't count; if there are
   * no others, it's text. Throws if no type fits.
   */
  static SqlType CommonType(const std::vector<Expr> &operands);

  /** Gives NULL, '18' or $1 a type if it's still Unknown. Does nothing for other expressions. */
  static void ResolveUnknown(Expr expr, const SqlType &type, BinderSherpa &sherpa);

  /**
   * Converts an operand to the target type. The value of a constant is converted right away,
   * anything else that has another type is wrapped in a cast.
   * @param operand the pointer that the parent expression owns it with
   */
  static void Coerce(std::unique_ptr<parser::AbstractExpression> &operand, const SqlType &target,
                     BinderSherpa &sherpa);

  /**
   * Checks that a bound expression can be used as a condition.
   * @param where name of the place, for the error message
   */
  static void CoerceToBoolean(Expr expr, const char *where, BinderSherpa &sherpa);

  /**
   * For x IN (SELECT ...): checks the number of columns and their types, and gives x the type that
   * it has in common with its column. The columns keep theirs, so x = column can still need a cast
   * of the column to the type of x.
   * @param fields x, or the a and b of (a, b) IN (SELECT ...)
   */
  static void CoerceInSubquery(std::span<std::unique_ptr<parser::AbstractExpression>> fields,
                               ManagedPointer<parser::SubqueryExpression> subquery,
                               BinderSherpa &sherpa);
};

} // namespace db7::binder
