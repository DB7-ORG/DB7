#pragma once

#include "parser/expressions/abstract_expression.hpp"

namespace db7::catalog {
class CatalogAccessor;
}

namespace db7::binder {
class BinderUtil {
public:
  BinderUtil() = delete;

  /**
   * Predicate for evaluating expressions that serve as WHERE clauses. This is mostly defined by
   * postgres and what we support, and should evolve as stuff gets fixed (mostly related to
   * literals, at the moment).
   * @param value expression that serves as the condition in a WHERE clause (SELECT, UPDATE, INSERT)
   */
  static void ValidateWhereClause(ManagedPointer<parser::AbstractExpression> value);

  /**
   * Attempt to convert the transient value to the desired type.
   * Note that type promotion could be an upcast or downcast size-wise.
   *
   * @param value The transient value to be checked and potentially promoted.
   * @param desired_type The type to promote the transient value to.
   */
  static void CheckAndTryPromoteType(const ManagedPointer<parser::ConstantValueExpression> value,
                                     const SqlType &desired);

  static std::optional<SqlType> CommonComparisonType(const SqlType &l, const SqlType &r);
};
} // namespace db7::binder