#pragma once

#include "parser/expressions/abstract_expression.hpp"
#include "shared/managed_pointer.hpp"

#include <vector>

namespace db7::binder {

/**
 * The select item that an ORDER BY expression refers to: ORDER BY 1 by position, ORDER BY x by
 * name. Throws if a position is not in the select list.
 * @param expr ORDER BY expression, not bound yet
 * @param select_items bound select list
 * @return the item, or nullptr if expr is an expression of its own
 */
ManagedPointer<parser::AbstractExpression>
FindSelectItem(ManagedPointer<parser::AbstractExpression> expr,
               const std::vector<ManagedPointer<parser::AbstractExpression>> &select_items);

/**
 * The select item that computes the same value, whatever its alias is.
 * @param expr bound expression
 * @param select_items bound select list
 * @return the item, or nullptr if there is none
 */
ManagedPointer<parser::AbstractExpression>
FindEqualSelectItem(ManagedPointer<parser::AbstractExpression> expr,
                    const std::vector<ManagedPointer<parser::AbstractExpression>> &select_items);

} // namespace db7::binder
