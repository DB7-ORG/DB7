#pragma once

#include "parser/expressions/abstract_expression.hpp"
#include "shared/managed_pointer.hpp"
#include "shared/types/sql_type_defs.hpp"

#include <memory>
#include <optional>
#include <vector>

namespace db7::parser {
class ComparisonExpression;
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
   * Converts an operand to the target type. Constants and parameters are converted in place.
   * @return a cast that the caller must put in place of the operand, or nullptr if it isn't needed
   */
  static std::unique_ptr<parser::AbstractExpression> Coerce(Expr operand, const SqlType &target,
                                                            BinderSherpa &sherpa);

  /**
   * Checks that a bound expression can be used as a condition, and makes an untyped NULL boolean.
   * @param where name of the place, for the error message
   */
  static void CoerceToBoolean(Expr expr, const char *where);

  /** For operands that are all NULL: the result is text, like SELECT NULL. */
  static void NullsToText(const std::vector<Expr> &operands);

  /** Checks the number of columns and their types in x IN (SELECT ...). */
  static void CheckInSubquery(ManagedPointer<parser::ComparisonExpression> expr);

  /**  */
  static void ConvertConstant(const ManagedPointer<parser::ConstantValueExpression> value,
                              const SqlType &desired);

private:
  /** Finds the common type between 2 expressions */
  static std::optional<SqlType> CommonComparisonType(const SqlType &l, const SqlType &r);
};

} // namespace db7::binder
