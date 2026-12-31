#include "binder/select_item_lookup.hpp"
#include "parser/expressions/column_value_expression.hpp"
#include "parser/expressions/constant_value_expression.hpp"
#include "shared/error/error_code.hpp"
#include "shared/error/exception.hpp"

#include <cstdint>
#include <fmt/format.h>

namespace db7::binder {
namespace {

using Expr = ManagedPointer<parser::AbstractExpression>;

// ORDER BY 2
Expr FindByPosition(const ManagedPointer<parser::ConstantValueExpression> constant,
                    const std::vector<Expr> &select_items) {
  if (!IsIntegral(constant->GetReturnValueType().GetTypeId())) {
    throw BINDER_EXCEPTION("non-integer constant in ORDER BY", ErrorCode::ERRCODE_SYNTAX_ERROR);
  }
  const int64_t position = constant->GetInteger().val_; // counted from 1
  if (position < 1 || position > static_cast<int64_t>(select_items.size())) {
    throw BINDER_EXCEPTION(fmt::format("ORDER BY position \"{}\" is not in select list", position),
                           ErrorCode::ERRCODE_UNDEFINED_COLUMN);
  }
  return select_items[position - 1];
}

// ORDER BY x
Expr FindByName(const ManagedPointer<parser::ColumnValueExpression> column,
                const std::vector<Expr> &select_items) {
  const Identifier &name = column->GetColumnName();
  if (name.empty() || !column->GetTableAlias().Empty()) return nullptr; // t.x is never an alias
  Expr found = nullptr;
  for (const auto &item : select_items) {
    if (item->GetExpressionName() != name) continue;
    // SELECT id, id is fine, because both sort the same way
    if (found != nullptr && !item->EqualsIgnoringAlias(*found)) {
      throw BINDER_EXCEPTION(fmt::format("ORDER BY \"{}\" is ambiguous", name.GetIdentifierName()),
                             ErrorCode::ERRCODE_AMBIGUOUS_COLUMN);
    }
    if (found == nullptr) found = item;
  }
  return found;
}

} // namespace

Expr FindSelectItem(const Expr expr, const std::vector<Expr> &select_items) {
  switch (expr->GetExpressionType()) {
  case parser::ExpressionType::VALUE_CONSTANT:
    return FindByPosition(expr.CastManagedPointerTo<parser::ConstantValueExpression>(),
                          select_items);
  case parser::ExpressionType::COLUMN_VALUE:
    return FindByName(expr.CastManagedPointerTo<parser::ColumnValueExpression>(), select_items);
  default: return nullptr;
  }
}

Expr FindEqualSelectItem(const Expr expr, const std::vector<Expr> &select_items) {
  for (const auto &item : select_items) {
    if (item->EqualsIgnoringAlias(*expr)) return item;
  }
  return nullptr;
}

} // namespace db7::binder
