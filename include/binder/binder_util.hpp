#pragma once

#include "parser/expressions/abstract_expression.hpp"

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
};
} // namespace db7::binder